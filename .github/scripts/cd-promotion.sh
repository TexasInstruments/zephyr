#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0
#
# Weekly promotion, run by .github/workflows/zephyr-cd.yml.
# Takes the newest Jenkins nightly in which every board passed (and reached the
# pass rate set in Jenkins, PROMOTION_PASS_THRESHOLD on the nightly job), moves the main
# branches of zephyr and ti-zephyr to the commits it tested (both or neither),
# adds one west.yml commit on ti-zephyr main that pins zephyr to the promotion
# tag, and tags both repositories cicd.<version>.<nightly time>.

set -euo pipefail

say() { printf '%s\n' "$*" >> "$GITHUB_STEP_SUMMARY"; }
die() { echo "ERROR: $*"; exit 1; }

Z_NEXT="$NEXT_BRANCH";     Z_MAIN="$MAIN_BRANCH"
T_NEXT="$TIZ_NEXT_BRANCH"; T_MAIN="$TIZ_MAIN_BRANCH"
for b in "$Z_NEXT" "$Z_MAIN" "$T_NEXT" "$T_MAIN"; do
  [[ "$b" =~ ^[A-Za-z0-9._/-]+$ ]] || die "not a valid branch name: '$b'"
done
[[ "$Z_NEXT" != "$Z_MAIN" ]] || die "zephyr next and main are the same branch ($Z_NEXT)"
[[ "$T_NEXT" != "$T_MAIN" ]] || die "ti-zephyr next and main are the same branch ($T_NEXT)"
echo "zephyr:    ${REPO}: ${Z_NEXT} -> ${Z_MAIN}"
echo "ti-zephyr: ${TIZ_REPO}: ${T_NEXT} -> ${T_MAIN}"

IGNORE=$(echo "${PROMOTION_IGNORE_BOARDS:-}" | tr 'A-Z,' 'a-z ' | xargs || true)
for b in $IGNORE; do
  [[ "$b" =~ ^[a-z0-9_-]+$ ]] || die "not a valid board name: '$b'"
done
ignored() { [[ " $IGNORE " == *" $1 "* ]]; }
if [[ -n "$IGNORE" ]]; then
  echo "boards not checked (PROMOTION_IGNORE_BOARDS): $IGNORE"
fi

VERSION=$(echo "$Z_MAIN" | grep -oE 'v[0-9]+\.[0-9]+\.[0-9]+' | head -n 1 || true)
if [[ ! "$VERSION" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
  die "the zephyr main branch '${Z_MAIN}' has no version (vX.Y.Z) for the tag"
fi
echo "promotion tags: cicd.${VERSION}.<nightly time>"
echo

URL="${SECRET_URL:-}"
[[ -n "$URL" ]] || die "no Jenkins address (secret JENKINS_URL)"
URL="${URL%/}"
H="${URL#*://}"; H="${H%%/*}"; H="${H%%:*}"
echo "::add-mask::$URL"; echo "::add-mask::$H"
JOPTS=(--noproxy "$H")
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
if [[ -n "${JENKINS_USER:-}" && -n "${JENKINS_TOKEN:-}" ]]; then
  (umask 077
   printf 'machine %s login %s password %s\n' "$H" "$JENKINS_USER" "$JENKINS_TOKEN" \
     > "$WORK/netrc")
  JOPTS+=(--netrc-file "$WORK/netrc")
fi

Z_API="https://api.github.com/repos/${REPO}"
T_API="https://api.github.com/repos/${TIZ_REPO}"
Z_TOKEN="$GH_TOKEN"                        # reads
T_TOKEN="${PROMO_TOKEN:-$GH_TOKEN}"        # reading a public repository works with either
P_TOKEN="${PROMO_TOKEN:-}"                 # pushes and tags, both repositories

# GitHub API helpers
gh_get() { curl -sf -H "Authorization: Bearer $1" \
                  -H "Accept: application/vnd.github+json" "$2"; }

tag_commit() {   # api token tag -> commit; empty = no such tag, ? = unreadable
  local CODE TYPE SHA
  CODE=$(curl -s -o "$WORK/tagref.json" -w '%{http_code}' -H "Authorization: Bearer $2" \
           -H "Accept: application/vnd.github+json" "${1}/git/ref/tags/${3}" || true)
  case "$CODE" in
    404) echo ""; return ;;
    200) : ;;
    *)   echo "?"; return ;;
  esac
  TYPE=$(jq -r '.object.type // empty' "$WORK/tagref.json" 2>/dev/null || true)
  SHA=$(jq -r '.object.sha // empty' "$WORK/tagref.json" 2>/dev/null || true)
  if [[ "$TYPE" == "tag" ]]; then
    SHA=$(gh_get "$2" "${1}/git/tags/${SHA}" | jq -r '.object.sha // empty' || true)
  fi
  [[ "$SHA" =~ ^[0-9a-f]{40}$ ]] && echo "$SHA" || echo "?"
}

make_tag() {   # name api push-token commit tag message; tried 3 times
  local NAME="$1" API="$2" PTOK="$3" SHA="$4" TAG="$5" MSG="$6" OBJ TCODE TRY
  for TRY in 1 2 3; do
    OBJ=$(curl -s -X POST -H "Authorization: Bearer $PTOK" \
            -H "Accept: application/vnd.github+json" "${API}/git/tags" \
            -d "$(jq -n --arg t "$TAG" --arg m "$MSG" --arg o "$SHA" \
                  '{tag:$t, message:$m, object:$o, type:"commit"}')" \
          | jq -r '.sha // empty' || true)
    if [[ -n "$OBJ" ]]; then
      TCODE=$(curl -s -o "$WORK/tag.json" -w '%{http_code}' -X POST \
        -H "Authorization: Bearer $PTOK" \
        -H "Accept: application/vnd.github+json" "${API}/git/refs" \
        -d "$(jq -n --arg r "refs/tags/$TAG" --arg s "$OBJ" '{ref:$r, sha:$s}')" || true)
      if [[ "$TCODE" == "201" ]]; then
        echo "Tagged ${NAME} ${TAG}"
        say "- **${NAME}**: tagged \`${TAG}\`."
        return 0
      fi
      echo "could not create the ${NAME} tag ref (HTTP ${TCODE}), try ${TRY}"
      cat "$WORK/tag.json" || true
    else
      echo "could not create the ${NAME} tag object, try ${TRY}"
    fi
    sleep 5
  done
  say "- **${NAME}**: tagging \`${TAG}\` FAILED."
  return 1
}

Z_MAIN_SHA=$(gh_get "$Z_TOKEN" "${Z_API}/git/ref/heads/${Z_MAIN}" | jq -r '.object.sha')
[[ "$Z_MAIN_SHA" =~ ^[0-9a-f]{40}$ ]] || die "cannot read zephyr ${Z_MAIN}"
T_MAIN_SHA=$(gh_get "$T_TOKEN" "${T_API}/git/ref/heads/${T_MAIN}" | jq -r '.object.sha')
[[ "$T_MAIN_SHA" =~ ^[0-9a-f]{40}$ ]] || die "cannot read ti-zephyr ${T_MAIN}"
echo "zephyr ${Z_MAIN} is at ${Z_MAIN_SHA:0:12}," \
     "ti-zephyr ${T_MAIN} is at ${T_MAIN_SHA:0:12}"

# The ti-zephyr west.yml commit: its first line starts with PIN_MARK.
# westpin reads (mode=rev) or sets (mode=pin) the revision of the project
# named zephyr; exit 3 = no projects list, 4 = not exactly one zephyr.
PIN_MARK="ci: pin zephyr to "
westpin() {
  awk "$@" '
  function indent(s) { match(s, /^ */); return RLENGTH }
  function unq(s) {
    sub(/^[ \t]+/, "", s); sub(/[ \t]+#.*$/, "", s); sub(/[ \t]+$/, "", s)
    if (s ~ /^".*"$/ || s ~ /^\047.*\047$/) s = substr(s, 2, length(s) - 2)
    return s
  }
  function keyof(i, ki,    s) {
    s = L[i]
    if (indent(s) == ki - 2 && s ~ /^ *- /) s = substr(s, ki - 1)      # "- key: v"
    else if (indent(s) == ki) s = substr(s, ki + 1)
    else return ""
    sub(/^ *- */, "", s)
    if (s !~ /^[A-Za-z_][A-Za-z0-9_-]*:/) return ""
    sub(/:.*/, "", s); return s
  }
  function valof(i,    s) { s = L[i]; sub(/^[^:]*:/, "", s); return unq(s) }
  { L[NR] = $0 }
  END {
    for (i = 1; i <= NR; i++) if (L[i] ~ /^ *projects:[ \t]*(#.*)?$/) { p = i; break }
    if (!p) exit 3
    pind = indent(L[p]); ii = -1; n = 0
    for (i = p + 1; i <= NR + 1; i++) {
      if (i <= NR && L[i] ~ /^[ \t]*(#.*)?$/) continue                   # blank or comment
      li = (i <= NR) ? indent(L[i]) : -1
      item = (i <= NR && L[i] ~ /^ *-( |$)/)
      if (ii < 0 && item && li >= pind) ii = li
      if (i > NR || li < ii || (li == ii && !item) || (ii < 0 && li <= pind)) {
        if (s) { E[n] = i - 1 }
        break
      }
      if (item && li == ii) { if (s) E[n] = i - 1; n++; S[n] = i; s = i }
    }
    ki = ii + 2; found = 0
    for (k = 1; k <= n; k++) {
      nm = 0; rv = 0
      for (i = S[k]; i <= E[k]; i++) {
        key = keyof(i, ki)
        if (key == "name") nm = i
        if (key == "revision") rv = i
      }
      if (nm && valof(nm) == "zephyr") { found++; zn = nm; zr = rv }
    }
    if (found != 1) exit 4
    if (mode == "rev") { if (zr) print valof(zr); exit 0 }
    for (i = 1; i <= NR; i++) {
      if (i == zr) {
        s = L[i]; match(s, /revision:[ \t]*/); head = substr(s, 1, RSTART + RLENGTH - 1)
        tail = substr(s, RSTART + RLENGTH); c = ""
        if (match(tail, /[ \t]+#.*$/)) c = substr(tail, RSTART)
        print head rev c; continue
      }
      print L[i]
      if (i == zn && !zr) {
        sp = ""; for (j = 0; j < ki; j++) sp = sp " "
        print sp "revision: " rev
      }
    }
  }'
}
zephyr_rev() { westpin -v mode=rev; }
pin_text() { westpin -v mode=pin -v rev="$1"; }
west_at() {   # api token commit -> west.yml at that commit
  gh_get "$2" "${1}/contents/west.yml?ref=${3}" | jq -r '.content // empty' | base64 -d
}
west_only_rev() {   # api token commit-a commit-b: west.yml equal apart from zephyr's revision
  local A B
  [[ "$3" =~ ^[0-9a-f]{40}$ && "$4" =~ ^[0-9a-f]{40}$ ]] || return 1
  A=$(west_at "$1" "$2" "$3" | pin_text "-") || return 1
  B=$(west_at "$1" "$2" "$4" | pin_text "-") || return 1
  [[ -n "$A" && "$A" == "$B" ]]
}
T_MAIN_TESTED="$T_MAIN_SHA"
MC=$(gh_get "$T_TOKEN" "${T_API}/git/commits/${T_MAIN_SHA}" || true)
if [[ "$(echo "$MC" | jq -r '.message // ""' 2>/dev/null | head -n 1)" == "${PIN_MARK}"* ]]; then
  T_MAIN_TESTED=$(echo "$MC" | jq -r '.parents[-1].sha // empty')
  echo "ti-zephyr ${T_MAIN} ends in the west.yml commit of a promotion;" \
       "it was tested as ${T_MAIN_TESTED:0:12}"
fi
echo

JOB_PATH="job/${JENKINS_JOB//\//\/job\/}"

# The pass rate every checked board needs: the default value of the parameter
# PROMOTION_PASS_THRESHOLD of the Jenkins nightly job, so it is set in Jenkins only.
# Pass rate = passed / (passed + failed), from the board's RESULT line.
# Not set or empty: no pass-rate check (any nightly in which every board passed).
PTREE='property%5BparameterDefinitions%5Bname,defaultParameterValue%5Bvalue%5D%5D%5D'
PDEF=$(curl -sf "${JOPTS[@]}" "${URL}/${JOB_PATH}/api/json?tree=${PTREE}" || true)
[[ -n "$PDEF" ]] || die "cannot read the parameters of the Jenkins job ${JENKINS_JOB}"
# Only a Jenkins job answer counts: anything else (a login page, broken JSON)
# stops here instead of reading as "no threshold set".
if ! echo "$PDEF" | jq -e '(.property | type) == "array"' > /dev/null 2>&1; then
  die "the Jenkins job ${JENKINS_JOB} did not answer with its parameters" \
      "(not a Jenkins job JSON answer)"
fi
MIN_RATE=$(echo "$PDEF" | jq -r '[.property[]?.parameterDefinitions[]?
            | select(.name == "PROMOTION_PASS_THRESHOLD")
            | (.defaultParameterValue.value // "" | tostring)][0] // ""' \
           | tr -d '[:space:]%') \
  || die "cannot read PROMOTION_PASS_THRESHOLD from the parameters of ${JENKINS_JOB}"
if [[ -n "$MIN_RATE" ]]; then
  if [[ ! "$MIN_RATE" =~ ^[0-9]+(\.[0-9]+)?$ ]] \
     || ! awk -v r="$MIN_RATE" 'BEGIN { exit !(r >= 0 && r <= 100) }'; then
    die "PROMOTION_PASS_THRESHOLD of ${JENKINS_JOB} must be a number from 0 to 100," \
        "not '${MIN_RATE}'"
  fi
  echo "pass rate needed on every checked board: ${MIN_RATE}% (PROMOTION_PASS_THRESHOLD in Jenkins)"
else
  echo "no PROMOTION_PASS_THRESHOLD on ${JENKINS_JOB}: the pass rate is not checked"
fi
JTREE='builds%5Bnumber,result,building,url,description,timestamp%5D%7B0,600%7D'
BUILDS=$(curl -sf "${JOPTS[@]}" "${URL}/${JOB_PATH}/api/json?tree=${JTREE}" \
         | jq -c '[.builds[]? | select(.building == false)
                   | select((.description // "") | startswith("nightly "))]')
COUNT=$(echo "$BUILDS" | jq 'length')
echo "Jenkins has $COUNT finished nightly builds to look through"
if [[ "$COUNT" == "0" ]]; then
  echo "No nightly builds at all. Is the nightly timer set on ${JENKINS_JOB}?"
fi
echo

NOW_MS=$(( $(date +%s) * 1000 ))
MAX_MS=$(( MAX_AGE_DAYS * 86400 * 1000 ))
PICK=""; PICK_TIZ=""; PICK_BUILD=""; PICK_SKIPPED=""; PICK_RT=""; PICK_WT=""; ALREADY=""; STOP=""
PICK_RATES=""; LOW_RATE=""
first() { grep -oE "$1" | head -n 1 | awk '{print $NF}' || true; }
boards() {   # awk filter on the BOARD_RESULT lines -> "name (result), ..."
  echo "$LINES" | awk -v ign=" $IGNORE " "$1" | paste -sd',' - | sed 's/,/, /g'
}

# board_counts BOARD_RESULT-line: P and F = the board's passed and failed tests,
# from its RESULT line in the nightly or, when the nightly has no counts, from
# the board build's own console (its url= in the line). No counts: P empty and
# F says why.
J_ORIGIN=$(echo "$URL" | sed -E 's#^(https?://[^/]+).*#\1#')
board_counts() {
  local L="$1" U CODE RL
  P=$(grep -oE ' passed=[0-9]+' <<< "$L" | head -n 1 | cut -d= -f2 || true)
  F=$(grep -oE ' failed=[0-9]+' <<< "$L" | head -n 1 | cut -d= -f2 || true)
  if [[ -z "$P" || -z "$F" ]]; then
    P=""; F=""
    U=$(grep -oE ' url=https?://[^ ]+' <<< "$L" | head -n 1 \
        | sed -E 's#^ url=https?://[^/]+##' || true)
    if [[ ! "$U" =~ ^(/[A-Za-z0-9_.-]+)*/job/[A-Za-z0-9_.%/-]+/[0-9]+/$ ]]; then
      F="no pass counts"; return
    fi
    CODE=$(curl -s "${JOPTS[@]}" -o "$WORK/board.txt" -w '%{http_code}' \
             "${J_ORIGIN}${U}consoleText" || true)
    if [[ "$CODE" != 200 ]]; then F="its console not readable, HTTP ${CODE:-?}"; return; fi
    RL=$(grep -aE 'RESULT: .* passed=[0-9]+ .*failed=[0-9]+' "$WORK/board.txt" | tail -n 1 || true)
    P=$(grep -oE ' passed=[0-9]+' <<< "$RL" | head -n 1 | cut -d= -f2 || true)
    F=$(grep -oE ' failed=[0-9]+' <<< "$RL" | head -n 1 | cut -d= -f2 || true)
    if [[ -z "$P" || -z "$F" ]]; then P=""; F="no pass counts"; return; fi
  fi
  if (( P + F == 0 )); then P=""; F="no test ran"; fi
}

# Why build #N cannot be promoted (WHYNOT), from its own console; empty =
# every checked board passed and the console names both commits and the run tag.
judge() {
  WHYNOT=""; SKIPPED=""; CHECKED=0; RATES=""
  LINES=$(echo "$CONSOLE" | grep -o 'BOARD_RESULT: .*' || true)
  if [[ -z "$LINES" ]]; then WHYNOT="SUCCESS but reported no boards - skipping"; return; fi
  # shellcheck disable=SC2016  # awk/jq program, not shell
  BAD=$(boards 'index(ign, " "$2" ")==0 && $3 != "SUCCESS" {print $2" ("$3")"}')
  if [[ -n "$BAD" ]]; then WHYNOT="$R but not every board passed: $BAD - skipping"; return; fi
  if [[ "$R" != "SUCCESS" ]]; then
    # Used only if Jenkins failed it for ignored boards alone.
    WHYF=$(echo "$CONSOLE" | grep -oE '(Boards failed|required boards not green): .*' \
           | sed -E 's/^[^:]*: //' | tr ',' ' ' || true)
    OTHER=""
    for b in $WHYF; do ignored "$b" || OTHER="$OTHER $b"; done
    if [[ -z "$WHYF" || -n "$OTHER" ]]; then
      WHYNOT="$R  - failed for a reason other than the ignored boards${OTHER:+ ($OTHER)},"
      WHYNOT+=" walking back"
      return
    fi
  fi
  CHECKED=$(echo "$LINES" | awk -v ign=" $IGNORE " 'index(ign, " "$2" ")==0' | wc -l | tr -d ' ')
  if [[ "$CHECKED" -eq 0 ]]; then WHYNOT="only ignored boards reported - skipping"; return; fi
  if [[ -n "$MIN_RATE" ]]; then
    # One "board rate" line per checked board (rate "-" = not known), and the
    # boards below MIN_RATE. The counts come from the board's RESULT line:
    # in BOARD_RESULT when the nightly has them, else from the board's console.
    local L B P F RL LOWL=""
    while IFS= read -r L; do
      B=$(awk '{print $2}' <<< "$L")
      ignored "$B" && continue
      board_counts "$L"
      if [[ -z "$P" ]]; then
        RATES+="${B} -"$'\n'; LOWL+="${LOWL:+, }${B} (${F})"; continue
      fi
      RL=$(awk -v p="$P" -v f="$F" 'BEGIN { printf "%.4f", 100 * p / (p + f) }')
      RATES+="${B} ${RL}"$'\n'
      # Compared on the counts, not on the rounded rate: below when
      # 100 * passed < threshold * (passed + failed).
      if awk -v p="$P" -v f="$F" -v m="$MIN_RATE" 'BEGIN { exit !(100 * p < m * (p + f)) }'; then
        LOWL+="${LOWL:+, }${B} ($(awk -v r="$RL" 'BEGIN { printf "%.1f%%", int(r * 10) / 10 }'))"
      fi
    done <<< "$LINES"
    if [[ -n "$LOWL" ]]; then
      WHYNOT="pass rate below ${MIN_RATE}% on: ${LOWL} - walking back"; return
    fi
  fi
  # shellcheck disable=SC2016  # awk/jq program, not shell
  SKIPPED=$(boards 'index(ign, " "$2" ")>0 {print $2" ("$3")"}')
  if [[ ! "$TC" =~ ^[0-9a-f]{40}$ ]]; then
    WHYNOT="console has no 'TI-ZEPHYR_COMMIT' line - skipping"; return
  fi
  if [[ -z "$RT" ]]; then
    WHYNOT="console has no 'CICD tag for this run' line (needed for the tag) - skipping"
  fi
}

# Newest nightly first: the first one in which every checked board passed.
# Builds older than one that tested the zephyr commit on main are never used.
SEEN_MAIN=""
for i in $(seq 0 $((COUNT - 1))); do
  B=$(echo "$BUILDS" | jq -c ".[$i]")
  N=$(echo "$B" | jq -r '.number')
  R=$(echo "$B" | jq -r '.result')
  T=$(echo "$B" | jq -r '.timestamp')
  C=$(echo "$B" | jq -r '.description' | awk '{print $NF}')
  AGE=$(( (NOW_MS - T) / 86400000 ))
  AT="  build #$N  ${C:0:12}  ${AGE}d ago"

  if [[ ! "$C" =~ ^[0-9a-f]{40}$ ]]; then
    echo "  build #$N  - description has no commit, skipping"; continue
  fi
  if [[ "$C" == "$Z_MAIN_SHA" ]]; then
    SEEN_MAIN="$N"
  elif [[ -n "$SEEN_MAIN" ]]; then
    STOP="zephyr ${Z_MAIN} already has the commit of build #${SEEN_MAIN};"
    STOP+=" nothing newer has passed on every board"
    break
  fi
  if [[ "$R" != "SUCCESS" && ! ( -n "$IGNORE" && "$R" == "FAILURE" ) ]]; then
    echo "$AT  $R  - a board failed, walking back"
    continue
  fi
  if (( (NOW_MS - T) > MAX_MS )); then
    STOP="the newest all-green nightly is build #$N, ${AGE} days old (limit ${MAX_AGE_DAYS})"
    break
  fi

  # Jenkins' SUCCESS is checked against the build's own console, which also
  # names the ti-zephyr commit and the run tag of this nightly.
  BURL=$(echo "$B" | jq -r '.url')
  CONSOLE=$(curl -sf "${JOPTS[@]}" "${BURL}consoleText" || true)
  TC=$(echo "$CONSOLE" | first 'TI-ZEPHYR_COMMIT: [0-9a-f]{40}')
  RT=$(echo "$CONSOLE" | first 'CICD tag for this run: cicd_zephyr_[0-9]{12}')
  WT=$(echo "$CONSOLE" | first 'BUILD_TYPE: (NIGHTLY|DEV)')
  if [[ "$WT" == DEV ]]; then
    echo "$AT  BUILD_TYPE DEV (not the nightly of the next branch) - skipping"
    continue
  fi
  judge
  if [[ -n "$WHYNOT" ]]; then
    echo "$AT  $WHYNOT"
    if [[ "$WHYNOT" == "pass rate below "* ]]; then
      LOW_RATE+="${LOW_RATE:+; }#${N}: ${WHYNOT#pass rate below "${MIN_RATE}"% on: }"
      LOW_RATE="${LOW_RATE% - walking back}"
    fi
    continue
  fi
  # shellcheck disable=SC2016  # awk program, not shell
  [[ -n "$RATES" ]] && PICK_RATES=$(printf '%s' "$RATES" \
    | awk '$2 != "-" { printf "%s %.1f%%\n", $1, int($2 * 10) / 10 }' \
    | paste -sd',' - | sed 's/,/, /g')

  if [[ "$C" == "$Z_MAIN_SHA" && ( "$TC" == "$T_MAIN_SHA" || "$TC" == "$T_MAIN_TESTED" ) ]]; then
    STOP="both mains already have build #$N (zephyr ${C:0:12}, ti-zephyr ${TC:0:12});"
    STOP+=" nothing newer has passed on every board"
    PICK="$C"; PICK_TIZ="$TC"; PICK_BUILD="$N"; PICK_SKIPPED="$SKIPPED"; PICK_RT="$RT"
    PICK_WT="$WT"; ALREADY=1
    break
  fi
  echo "  build #$N  zephyr ${C:0:12}  ti-zephyr ${TC:0:12}  ${AGE}d ago  $R" \
       " - all $CHECKED checked boards green${SKIPPED:+, not checked: $SKIPPED}"
  PICK="$C"; PICK_TIZ="$TC"; PICK_BUILD="$N"; PICK_SKIPPED="$SKIPPED"; PICK_RT="$RT"; PICK_WT="$WT"
  break
done

echo
if [[ -n "$ALREADY" ]]; then
  echo "Both mains already have build #${PICK_BUILD}; checking that both repositories carry its tag"
fi
if [[ -z "$PICK" ]]; then
  MSG="${STOP:-no all-green nightly build was found}"
  if [[ -n "$MIN_RATE" && -z "$STOP" ]]; then
    MSG="no nightly build was found in which every checked board passed"
    MSG+=" and reached ${MIN_RATE}%"
  fi
  echo "NOT PROMOTING: $MSG"
  say "### Weekly promotion: nothing promoted"; say; say "$MSG"
  [[ -n "$LOW_RATE" ]] && say "Below the pass rate (${MIN_RATE}%," \
                               "PROMOTION_PASS_THRESHOLD in Jenkins): ${LOW_RATE}."
  exit 0
fi

REPORT_ONLY=""
if [[ "${PROMOTION_ENABLED:-false}" != "true" ]]; then
  REPORT_ONLY="PROMOTION_ENABLED is not 'true': reporting only, nothing pushed."
fi
SNAP_TAG="cicd.${VERSION}.${PICK_RT#cicd_zephyr_}"
TIZ_TXT="\`${PICK_TIZ:0:12}\`"
WHICH="every required board"; [[ -n "$PICK_SKIPPED" ]] && WHICH="every checked board"
PAIR="zephyr \`${PICK:0:12}\` with ti-zephyr ${TIZ_TXT}"
say "### Weekly promotion"; say
if [[ -n "$ALREADY" ]]; then
  say "Both mains already have Jenkins nightly build #${PICK_BUILD} (${PAIR});" \
      "nothing newer has passed on every board."
else
  say "Jenkins nightly build #${PICK_BUILD}: ${WHICH} green on ${PAIR}."
fi
say "Promotion tag and snapshot name: \`${SNAP_TAG}\` (nightly run \`${PICK_RT}\`)."
[[ -n "$PICK_SKIPPED" ]] && say "Not checked (ignore list): ${PICK_SKIPPED}."
if [[ -n "$MIN_RATE" ]]; then
  say "Pass rate needed on every checked board: ${MIN_RATE}%" \
      "(PROMOTION_PASS_THRESHOLD in Jenkins). Build #${PICK_BUILD}: ${PICK_RATES}."
  [[ -n "$LOW_RATE" ]] && say "Newer nightlies not used, below ${MIN_RATE}%: ${LOW_RATE}."
fi
[[ -n "$REPORT_ONLY" ]] && say "${REPORT_ONLY}"
say

# Every check runs for both repositories before anything is pushed.
# ST: push, same (already promoted) or fail (WHY says why).
declare -A ST WHY AHEADN
bad() { ST[$NAME]=fail; WHY[$NAME]="$*"; }
NEED_APP="no token with write access (set up the promotion GitHub App:"
NEED_APP+=" secrets PROMOTION_APP_CLIENT_ID and PROMOTION_APP_KEY)"

check() {   # name api read-token push-token next main commit
  local NAME="$1" API="$2" TOK="$3" PTOK="$4" NEXT="$5" MAIN="$6" SHA="$7" S
  S=$(gh_get "$TOK" "${API}/compare/${SHA}...${NEXT}" | jq -r '.status' || true)
  if [[ "$S" != "ahead" && "$S" != "identical" ]]; then
    bad "tested commit \`${SHA:0:12}\` is not on \`${NEXT}\` any more (\`${S:-unreadable}\`)"
    return
  fi
  S=$(gh_get "$TOK" "${API}/compare/${MAIN}...${SHA}" | jq -r '.status' || true)
  case "$S" in
    identical) ST[$NAME]=same; return ;;
    ahead) : ;;
    behind) bad "\`${MAIN}\` is already past the tested commit \`${SHA:0:12}\`"; return ;;
    *) bad "\`${MAIN}\` has diverged (\`${S:-unreadable}\`); a fast-forward is not possible"
       return ;;
  esac
  AHEADN[$NAME]=$(gh_get "$TOK" "${API}/compare/${MAIN}...${SHA}" | jq -r '.ahead_by' || echo "?")
  if [[ -z "$REPORT_ONLY" && -z "$PTOK" ]]; then bad "$NEED_APP"; return; fi
  ST[$NAME]=push
}

check "zephyr" "$Z_API" "$Z_TOKEN" "$P_TOKEN" "$Z_NEXT" "$Z_MAIN" "$PICK"

# ti-zephyr main = the tested commit + one west.yml commit. PIN_KIND ff: main
# is behind the tested commit; replace: main ends in earlier west.yml commits
# of the CI (nothing else), which the new one replaces with a force push.
PIN_PARENTS=""; PIN_KIND=""; PIN_SHA=""; PIN_OLD_REV=""; PIN_DROP=""
COMPLETE='(.status == "ahead" or .status == "diverged") and (.ahead_by | type == "number")
          and .ahead_by > 0 and ((.commits // []) | length) == .ahead_by'
# shellcheck disable=SC2016  # awk/jq program, not shell
NOT_PIN='[.commits[]? | select((.commit.message // "") | startswith($m) | not) | .sha[0:12]]
         | join(", ")'
check_pin() {   # api read-token push-token next main commit main-sha
  local NAME="ti-zephyr" API="$1" TOK="$2" PTOK="$3" NEXT="$4" MAIN="$5" SHA="$6" MSHA="$7"
  local S CJ XJ BAD FILES REV WY MB
  S=$(gh_get "$TOK" "${API}/compare/${SHA}...${NEXT}" | jq -r '.status' || true)
  if [[ "$S" != "ahead" && "$S" != "identical" ]]; then
    bad "tested commit \`${SHA:0:12}\` is not on \`${NEXT}\` any more (\`${S:-unreadable}\`)"
    return
  fi
  CJ=$(gh_get "$TOK" "${API}/compare/${MAIN}...${SHA}" || true)
  S=$(echo "$CJ" | jq -r '.status // empty' 2>/dev/null || true)
  case "$S" in
    ahead|identical)
      PIN_PARENTS="$SHA"; PIN_KIND="ff"
      AHEADN[$NAME]=$(echo "$CJ" | jq -r '.ahead_by // "?"') ;;
    behind|diverged)
      # main has commits the tested one has not: only the CI's west.yml
      # commits are allowed, and the list of them must be complete.
      XJ=$(gh_get "$TOK" "${API}/compare/${SHA}...${MAIN}" || true)
      if [[ -z "$XJ" ]] || ! echo "$XJ" | jq -e "$COMPLETE" >/dev/null 2>&1; then
        bad "cannot read exactly what \`${MAIN}\` has that \`${SHA:0:12}\` has not," \
            "so nothing is replaced"
        return
      fi
      BAD=$(echo "$XJ" | jq -r --arg m "$PIN_MARK" "$NOT_PIN")
      FILES=$(echo "$XJ" | jq -r '[.files[]?.filename] | unique | join(", ")')
      if [[ -n "$BAD" || ( -n "$FILES" && "$FILES" != "west.yml" ) ]]; then
        bad "\`${MAIN}\` has changes that are not on \`${NEXT}\` and are not the promotion's" \
            "west.yml commits${BAD:+ (commits ${BAD})}${FILES:+ (files ${FILES})};" \
            "main is changed only by the CI, so a person must sort this out"
        return
      fi
      MB=$(echo "$XJ" | jq -r '.merge_base_commit.sha // empty')
      if ! west_only_rev "$API" "$TOK" "$MB" "$MSHA"; then
        bad "west.yml on \`${MAIN}\` differs from \`${NEXT}\`'s in more than the zephyr" \
            "revision (or cannot be read), so nothing is replaced;" \
            "main is changed only by the CI, so a person must sort this out"
        return
      fi
      if [[ "$S" == behind ]]; then
        REV=$(west_at "$API" "$TOK" "$MSHA" | zephyr_rev || true)
        if [[ "$REV" == "$SNAP_TAG" ]]; then ST[$NAME]=same; return; fi
        AHEADN[$NAME]=0
      else
        AHEADN[$NAME]=$(echo "$CJ" | jq -r '.ahead_by // "?"')
      fi
      PIN_PARENTS="$SHA"; PIN_KIND="replace"
      PIN_DROP=$(echo "$XJ" | jq -r '[.commits[]?.sha[0:12]] | join(", ")') ;;
    *)
      bad "cannot compare \`${MAIN}\` with the tested commit (\`${S:-unreadable}\`)"; return ;;
  esac
  if [[ -z "$REPORT_ONLY" && -z "$PTOK" ]]; then bad "$NEED_APP"; return; fi
  WY=$(west_at "$API" "$TOK" "$SHA" || true)
  if [[ -z "$WY" ]]; then
    bad "cannot read west.yml at the tested commit \`${SHA:0:12}\`"; return
  fi
  if ! PIN_OLD_REV=$(printf '%s\n' "$WY" | zephyr_rev); then
    bad "west.yml at the tested commit \`${SHA:0:12}\` has no single project named zephyr" \
        "in its projects list"
    return
  fi
  PIN_OLD_REV="${PIN_OLD_REV:-(none, west default)}"
  ST[$NAME]=push
}

make_pin() {   # api push-token tested-commit -> PIN_SHA (on no branch yet)
  local API="$1" PTOK="$2" SHA="$3" OLD NEW BLOB BASE TREE MSG PJ PA
  post() {
    curl -s -X POST -H "Authorization: Bearer $PTOK" -H "Accept: application/vnd.github+json" \
      "${API}/$1" -d "$2" | jq -r '.sha // empty' || true
  }
  OLD=$(west_at "$API" "$PTOK" "$SHA" || true)
  if ! NEW=$(printf '%s\n' "$OLD" | pin_text "$SNAP_TAG"); then
    echo "west.yml at ${SHA:0:12}: no single project named zephyr to change"; return 1
  fi
  BLOB=$(post git/blobs "$(jq -n --arg c "$NEW" '{content: ($c + "\n"), encoding: "utf-8"}')")
  BASE=$(gh_get "$PTOK" "${API}/git/commits/${SHA}" | jq -r '.tree.sha // empty' || true)
  if [[ -z "$BLOB" || -z "$BASE" ]]; then
    echo "could not prepare the west.yml commit (blob '${BLOB}', tree '${BASE}')"; return 1
  fi
  TREE=$(post git/trees "$(jq -n --arg b "$BASE" --arg s "$BLOB" \
    '{base_tree: $b, tree: [{path: "west.yml", mode: "100644", type: "blob", sha: $s}]}')")
  MSG=$(printf '%s\n' "${PIN_MARK}${SNAP_TAG}" "" \
    "west.yml: zephyr revision ${PIN_OLD_REV}" \
    "-> ${SNAP_TAG}, the zephyr commit ${PICK:0:12}" \
    "that Jenkins nightly build #${PICK_BUILD} (run ${PICK_RT})" \
    "tested together with ti-zephyr ${SHA:0:12}." \
    "Made by the weekly promotion; the ti-zephyr tag ${SNAP_TAG}" \
    "is on this commit, so it brings exactly the tested zephyr." "" \
    "Tested ti-zephyr commit: ${SHA}")
  read -r -a PA <<< "$PIN_PARENTS"
  PJ=$(printf '%s\n' "${PA[@]}" | jq -R . | jq -sc .)
  PIN_SHA=$(post git/commits "$(jq -n --arg m "$MSG" --arg t "$TREE" --argjson p "$PJ" \
    '{message: $m, tree: $t, parents: $p}')")
  if [[ ! "$PIN_SHA" =~ ^[0-9a-f]{40}$ ]]; then
    echo "could not create the west.yml commit (tree '${TREE}')"; PIN_SHA=""; return 1
  fi
  echo "west.yml commit ${PIN_SHA:0:12}: zephyr ${PIN_OLD_REV} -> ${SNAP_TAG}" \
       "(parents: ${PIN_PARENTS})"
}

check_pin "$T_API" "$T_TOKEN" "$P_TOKEN" "$T_NEXT" "$T_MAIN" "$PICK_TIZ" "$T_MAIN_SHA"
T_TAG_AT="$PICK_TIZ"
[[ "${ST[ti-zephyr]:-}" == same ]] && T_TAG_AT="$T_MAIN_SHA"

# Both repositories get the tag. A tag is never moved: one on another
# commit stops the promotion.
declare -A TS
for NAME in zephyr ti-zephyr; do
  [[ "${ST[$NAME]}" == fail ]] && continue
  if [[ "$NAME" == zephyr ]]; then
    X=$(tag_commit "$Z_API" "$Z_TOKEN" "$SNAP_TAG"); W="$PICK"
  else
    X=$(tag_commit "$T_API" "$T_TOKEN" "$SNAP_TAG"); W="$T_TAG_AT"
    [[ "${ST[ti-zephyr]}" == push ]] && W="(the new west.yml commit)"
  fi
  if [[ -z "$X" ]]; then TS[$NAME]=new
  elif [[ "$X" == "$W" ]]; then TS[$NAME]=tagged
  elif [[ "$X" == "?" ]]; then bad "cannot read whether the tag \`${SNAP_TAG}\` exists"
  else bad "the tag \`${SNAP_TAG}\` already exists on another commit (\`${X:0:12}\`)"
  fi
done
NOTE=""
[[ -n "$PICK_SKIPPED" ]] && NOTE="Not checked (ignore list): ${PICK_SKIPPED}"
[[ -n "$MIN_RATE" ]] && NOTE+="${NOTE:+$'\n'}Pass rate needed ${MIN_RATE}%: ${PICK_RATES}"
tag_msg() {   # next main commit other-name other-commit
  printf '%s\n' "CI/CD snapshot ${SNAP_TAG}" "" "Promoted $1 -> $2." \
    "Every checked board passed on this commit in Jenkins nightly build #${PICK_BUILD}" \
    "(run ${PICK_RT}), tested together with $4 $5." "Commit: $3"
  printf '%s' "$NOTE"
}
tag_one() {   # zephyr|ti-zephyr: makes its tag if it is missing; 1 = failed
  local MSG
  [[ "${TS[$1]:-}" == new ]] || return 0
  if [[ "$1" == zephyr ]]; then
    MSG=$(tag_msg "$Z_NEXT" "$Z_MAIN" "$PICK" ti-zephyr "$PICK_TIZ")
    make_tag "zephyr" "$Z_API" "$P_TOKEN" "$PICK" "$SNAP_TAG" "$MSG" || return 1
  else
    MSG=$(tag_msg "$T_NEXT" "$T_MAIN" "$PICK_TIZ" zephyr "$PICK")
    MSG+=$(printf '\nThis tag is on the west.yml commit %s: the tested commit %s\n%s' \
      "$T_TAG_AT" "${PICK_TIZ:0:12}" "with zephyr revision ${SNAP_TAG} in west.yml.")
    make_tag "ti-zephyr" "$T_API" "$P_TOKEN" "$T_TAG_AT" "$SNAP_TAG" "$MSG" || return 1
  fi
  TS[$1]=made
}
tag_all() {   # both repositories; 1 = one failed
  local RC=0 NAME
  tag_one zephyr || RC=1
  tag_one ti-zephyr || RC=1
  for NAME in zephyr ti-zephyr; do
    [[ "${TS[$NAME]:-}" == tagged ]] && say "- **${NAME}**: already tagged \`${SNAP_TAG}\`."
  done
  return $RC
}
snapshot_due() {   # hands the pair to the snapshot job
  if [[ "${SNAPSHOT_ENABLED:-false}" != "true" ]]; then
    say "SNAPSHOT_ENABLED is not 'true': no snapshot started."; return
  fi
  { echo "snapshot=true"
    echo "tag=${SNAP_TAG}"
    echo "run_tag=${PICK_RT}"
    echo "run_type=${PICK_WT:-NIGHTLY}"
    echo "zephyr_commit=${PICK}"
    echo "ti_zephyr_commit=${PICK_TIZ}"
    echo "nightly_build=${PICK_BUILD}"
    echo "ignored_boards=${IGNORE}"; } >> "${GITHUB_OUTPUT:-/dev/null}"
  say "Snapshot \`${SNAP_TAG}\`: starts next, in the job *CI/CD snapshot*."
}
for NAME in zephyr ti-zephyr; do
  echo "  ${NAME}: ${ST[$NAME]}${WHY[$NAME]:+ - ${WHY[$NAME]}}"
done
echo

if [[ "${ST[zephyr]}" == fail || "${ST[ti-zephyr]}" == fail ]]; then
  echo "NOT PROMOTING: zephyr and ti-zephyr are promoted together, and one of them has a problem."
  say "**Nothing promoted.** zephyr and ti-zephyr are promoted together," \
      "and one of them has a problem:"
  say
  for NAME in zephyr ti-zephyr; do
    if [[ "${ST[$NAME]}" == fail ]]; then say "- **${NAME}**: ${WHY[$NAME]}."
    else say "- **${NAME}**: OK, but not promoted because the other repository has a problem."
    fi
  done
  exit 1
fi

if [[ "${ST[zephyr]}" == same && "${ST[ti-zephyr]}" == same ]]; then
  # Both mains are there, but an earlier run did not finish the tags.
  NEWN=0
  [[ "${TS[zephyr]:-}" == new ]] && NEWN=$((NEWN + 1))
  [[ "${TS[ti-zephyr]:-}" == new ]] && NEWN=$((NEWN + 1))
  if [[ "$NEWN" -gt 0 ]]; then
    if [[ -n "$REPORT_ONLY" ]]; then
      echo "$REPORT_ONLY"
      say "Would finish tagging this pair \`${SNAP_TAG}\`" \
          "(one repository has the tag, the other not)."
      exit 0
    fi
    if [[ -z "$P_TOKEN" ]]; then
      say "**Not tagged:** no token with write access (set up the promotion GitHub App)."
      exit 1
    fi
    echo "Finishing the tags of build #${PICK_BUILD}: ${SNAP_TAG}"
    tag_all || { say "**Tagging failed.** Run the workflow again to finish it."; exit 1; }
    snapshot_due
    exit 0
  fi
  echo "Both mains are already at build #${PICK_BUILD}; nothing to do"
  say "Both \`${Z_MAIN}\` and \`${T_MAIN}\` already have this pair; nothing to do."
  exit 0
fi

if [[ -n "$REPORT_ONLY" ]]; then
  echo "$REPORT_ONLY"
  if [[ "${ST[zephyr]}" == same ]]; then say "- **zephyr**: \`${Z_MAIN}\` already up to date."
  else
    say "- **zephyr**: would fast-forward \`${Z_MAIN}\` to \`${PICK:0:12}\`," \
        "${AHEADN[zephyr]} commits."
  fi
  PIN_TXT="one commit setting west.yml's zephyr revision \`${PIN_OLD_REV}\` -> \`${SNAP_TAG}\`"
  if [[ "${ST[ti-zephyr]}" == same ]]; then say "- **ti-zephyr**: \`${T_MAIN}\` already up to date."
  elif [[ "$PIN_KIND" == ff ]]; then
    say "- **ti-zephyr**: would move \`${T_MAIN}\` to \`${PICK_TIZ:0:12}\`" \
        "(${AHEADN[ti-zephyr]} commits) plus ${PIN_TXT}."
  else
    say "- **ti-zephyr**: would set \`${T_MAIN}\` to \`${PICK_TIZ:0:12}\`" \
        "(${AHEADN[ti-zephyr]} new commits from next) plus ${PIN_TXT}," \
        "replacing the earlier west.yml commit(s) ${PIN_DROP} (force push of \`${T_MAIN}\`)."
  fi
  say "- Would tag both repositories \`${SNAP_TAG}\`," \
      "then start the snapshot (if SNAPSHOT_ENABLED is 'true')."
  exit 0
fi

# zephyr only fast-forwards. ti-zephyr is force-pushed only to replace the
# CI's own west.yml commit, and only if main has not moved since the check.
PUSHED=""; FAILED=""
lease_ok() {   # api token main expected-sha
  local NOW
  NOW=$(gh_get "$2" "${1}/git/ref/heads/${3}" | jq -r '.object.sha // empty' || true)
  [[ "$NOW" == "$4" ]] && return 0
  echo "ti-zephyr ${3} moved from ${4:0:12} to ${NOW:-unreadable} since it was checked:" \
       "not replacing it"
  return 1
}
push() {   # name api push-token main commit [force expected-sha]
  local NAME="$1" API="$2" PTOK="$3" MAIN="$4" SHA="$5" FORCE="${6:-false}" WAS="${7:-}" CODE
  if [[ "$FORCE" == true ]] && ! lease_ok "$API" "$PTOK" "$MAIN" "$WAS"; then
    say "- **${NAME}**: \`${MAIN}\` changed while the promotion ran, so it was not replaced." \
        "Run the workflow again."
    FAILED="$NAME"; return
  fi
  CODE=$(curl -s -o "$WORK/push.json" -w '%{http_code}' -X PATCH \
    -H "Authorization: Bearer $PTOK" \
    -H "Accept: application/vnd.github+json" \
    "${API}/git/refs/heads/${MAIN}" \
    -d "{\"sha\":\"${SHA}\",\"force\":${FORCE}}")
  if [[ "$CODE" != "200" ]]; then
    echo "PUSH REFUSED ${NAME} (HTTP $CODE):"; cat "$WORK/push.json"
    if [[ "$FORCE" == true ]]; then
      say "- **${NAME}**: GitHub refused the push (HTTP $CODE)." \
          "Replacing last week's west.yml commit needs a force push: the promotion GitHub App" \
          "must be allowed to force-push \`${MAIN}\` (bypass list of its protection)."
    else
      say "- **${NAME}**: GitHub refused the push (HTTP $CODE). Usually the promotion" \
          "GitHub App is not on the bypass list of the protected \`${MAIN}\`."
    fi
    FAILED="$NAME"; return
  fi
  echo "Promoted ${NAME}: ${MAIN} is now at ${SHA:0:12}${6:+ (force push)}"
  if [[ "$FORCE" == true ]]; then
    say "- **${NAME}**: \`${MAIN}\` set to \`${SHA:0:12}\`" \
        "(${AHEADN[$NAME]} new commits from next), replacing the earlier west.yml" \
        "commit(s) ${PIN_DROP} (force push; each stays reachable through its tag)."
  else
    say "- **${NAME}**: \`${MAIN}\` fast-forwarded to \`${SHA:0:12}\` (${AHEADN[$NAME]} commits)."
  fi
  PUSHED="${PUSHED} ${NAME}"
}

# The west.yml commit is made before anything moves: if it cannot be made,
# neither main changes.
if [[ "${ST[ti-zephyr]}" == push ]]; then
  if ! make_pin "$T_API" "$P_TOKEN" "$PICK_TIZ"; then
    echo "NOT PROMOTING: the ti-zephyr west.yml commit could not be made; nothing was pushed."
    say "**Nothing promoted.** The ti-zephyr west.yml commit (zephyr revision \`${SNAP_TAG}\`)" \
        "could not be made, so neither main moved. Run the workflow again;" \
        "if it fails again, see the log."
    exit 1
  fi
  T_TAG_AT="$PIN_SHA"
  if [[ "$PIN_KIND" == replace ]] && ! lease_ok "$T_API" "$P_TOKEN" "$T_MAIN" "$T_MAIN_SHA"; then
    say "**Nothing promoted.** ti-zephyr \`${T_MAIN}\` changed while the promotion ran." \
        "Run the workflow again."
    exit 1
  fi
fi
[[ "${ST[zephyr]}" == push ]] && push "zephyr" "$Z_API" "$P_TOKEN" "$Z_MAIN" "$PICK"
# The zephyr tag comes before the ti-zephyr push: ti-zephyr main names it in west.yml.
if [[ -z "$FAILED" ]] && ! tag_one zephyr; then
  echo "NOT MOVING ti-zephyr: the zephyr tag ${SNAP_TAG} could not be made;" \
       "run the workflow again."
  say
  say "**Partly promoted:** zephyr \`${Z_MAIN}\` is at \`${PICK:0:12}\`, but its tag" \
      "\`${SNAP_TAG}\` could not be made, so ti-zephyr was not moved (its west.yml" \
      "would name a missing tag). Run the workflow again: it makes the tag and" \
      "then promotes ti-zephyr."
  exit 1
fi
if [[ -z "$FAILED" && "${ST[ti-zephyr]}" == push ]]; then
  if [[ "$PIN_KIND" == replace ]]; then
    push "ti-zephyr" "$T_API" "$P_TOKEN" "$T_MAIN" "$PIN_SHA" true "$T_MAIN_SHA"
  else
    push "ti-zephyr" "$T_API" "$P_TOKEN" "$T_MAIN" "$PIN_SHA"
  fi
  if [[ -z "$FAILED" ]]; then
    say "  (\`${PIN_SHA:0:12}\` = the tested \`${PICK_TIZ:0:12}\` plus west.yml's zephyr" \
        "revision \`${PIN_OLD_REV}\` -> \`${SNAP_TAG}\`; its only parent is the tested commit)"
  fi
fi
[[ "${ST[zephyr]}" == same ]] && say "- **zephyr**: \`${Z_MAIN}\` already up to date."
[[ "${ST[ti-zephyr]}" == same ]] && say "- **ti-zephyr**: \`${T_MAIN}\` already up to date."

if [[ -n "$FAILED" ]]; then
  if [[ -n "$PUSHED" ]]; then
    echo "PARTIAL: promoted${PUSHED}, but ${FAILED} failed." \
         "Fix it and run the workflow again; it finishes the same pair."
    say
    say "**Partly promoted:**${PUSHED} moved, ${FAILED} did not. Fix the cause and run" \
        "the workflow again: it finds the same build and promotes ${FAILED} to match."
  fi
  exit 1
fi

if ! tag_all; then
  echo "PROMOTED, BUT TAGGING FAILED: run the workflow again;" \
       "it finishes the tags and then the snapshot."
  say
  say "**Promoted, but tagging failed.** Run the workflow again: it finds the same pair" \
      "on both mains, finishes the tags, and then starts the snapshot."
  exit 1
fi
snapshot_due
exit 0
