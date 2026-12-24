#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0
#
# CI/CD snapshot after a promotion, run by .github/workflows/zephyr-cd.yml.
# Starts the Jenkins job SNAPSHOT_JOB with the promotion tag (it builds the SDK
# installers from the tag, writes snapshot.json next to the nightly's test
# reports and starts the publish job), waits for it and shows its summary.

set -euo pipefail

nolinks() { sed -E 's#https?://[^[:space:]|)"<>]+#(link removed)#g'; }
say() { printf '%s\n' "$*" | nolinks >> "$GITHUB_STEP_SUMMARY"; }
fail() { echo "ERROR: $*" | nolinks; say; say "**Snapshot not published:** $*"; exit 1; }

TAG="${P_TAG:-}"
RUN_TYPE="${P_RUN_TYPE:-NIGHTLY}"
[[ "$RUN_TYPE" =~ ^(NIGHTLY|DEV)$ ]] || RUN_TYPE=NIGHTLY
IGNORE=$(echo "${P_IGNORED:-}" | tr 'A-Z,' 'a-z ' | xargs || true)
if [[ ! "$TAG" =~ ^cicd\.v[0-9]+\.[0-9]+\.[0-9]+\.([0-9]{12})$ ]]; then
  fail "not a snapshot tag: '${TAG}' (expected for example cicd.v4.4.0.202612141940)"
fi
RUN_TAG="cicd_zephyr_${BASH_REMATCH[1]}"
if [[ "${P_RUN_TAG:-}" != "$RUN_TAG" ]]; then
  fail "the tag ${TAG} does not match the nightly run '${P_RUN_TAG:-}'"
fi
[[ "$IGNORE" =~ ^[a-z0-9_\ -]*$ ]] || fail "ignore list: only board names, comma or space separated"
JOB_SHORT="${SNAPSHOT_JOB##*/}"

echo "snapshot ${TAG}: nightly run ${RUN_TAG} (${RUN_TYPE})"
say "### CI/CD snapshot \`${TAG}\`"; say
say "Promotion of Jenkins nightly build #${P_BUILD:-?}." \
    "Test reports: nightly run \`${RUN_TAG}\`. Installers built from the tag."
say "Done by the Jenkins job \`${JOB_SHORT}\`: it builds the installers, writes snapshot.json," \
    "copies it next to the test reports and starts the publish job."
say

# The installers take zephyr from ti-zephyr's west.yml at the tag: the
# promotion pins it to the tag, so they have exactly the tested zephyr.
WEST=$(curl -sf -H "Authorization: Bearer $GH_TOKEN" -H "Accept: application/vnd.github+json" \
         "https://api.github.com/repos/${TIZ_REPO}/contents/west.yml?ref=${TAG}" \
       | jq -r '.content // empty' | base64 -d || true)
[[ -n "$WEST" ]] || fail "cannot read west.yml of ti-zephyr at ${TAG}"
PINNED="^[[:space:]]+revision:[[:space:]]*[\"']?${TAG//./\\.}[\"']?([[:space:]]|$)"
if ! grep -qE "$PINNED" <<< "$WEST"; then
  fail "ti-zephyr ${TAG} does not pin zephyr to ${TAG} in its west.yml," \
       "so the installers would not have the tested zephyr"
fi
say "zephyr: ti-zephyr \`${TAG}\` pins zephyr to \`${TAG}\` in its west.yml," \
    "so the installers have exactly the tested zephyr."

URL="${SECRET_URL:-}"
[[ -n "$URL" ]] || fail "no Jenkins address (secret JENKINS_URL)"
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
JOB="${URL}/job/${SNAPSHOT_JOB//\//\/job\/}"
curl -sf "${JOPTS[@]}" -o /dev/null "${URL}/api/json" \
  || fail "cannot reach Jenkins, or its user/token is wrong (secrets JENKINS_*)"
PN=$(curl -sf "${JOPTS[@]}" "${JOB}/api/json?tree=property%5BparameterDefinitions%5Bname%5D%5D" \
       | jq -r '.property[]?.parameterDefinitions[]?.name' 2>/dev/null || true)
[[ -n "$PN" ]] || fail "the Jenkins job ${SNAPSHOT_JOB} is not there" \
                      "(or this Jenkins user cannot see it)"
for p in SNAPSHOT_TAG RUN_TAG RUN_TYPE IGNORE_BOARDS CHECK_ONLY; do
  grep -qx "$p" <<< "$PN" || fail "the Jenkins job ${SNAPSHOT_JOB} has no ${p} parameter:" \
                                  "put the current Zephyr_CICD_Snapshot.Jenkinsfile in it"
done

# Start the Jenkins job and wait for it.
CR=$(curl -sf "${JOPTS[@]}" -c "$WORK/jar" "${URL}/crumbIssuer/api/json" || true)
F=$(echo "$CR" | jq -r '.crumbRequestField // empty' 2>/dev/null || true)
C=$(echo "$CR" | jq -r '.crumb // empty' 2>/dev/null || true)
CODE=$(curl -s "${JOPTS[@]}" -b "$WORK/jar" -c "$WORK/jar" -D "$WORK/hdr" -o /dev/null \
         -w '%{http_code}' -X POST ${F:+-H "$F: $C"} \
         --data-urlencode "SNAPSHOT_TAG=${TAG}" --data-urlencode "RUN_TAG=${RUN_TAG}" \
         --data-urlencode "RUN_TYPE=${RUN_TYPE}" --data-urlencode "IGNORE_BOARDS=${IGNORE}" \
         --data-urlencode "CHECK_ONLY=false" \
         "${JOB}/buildWithParameters" || true)
Q=$(grep -i '^location:' "$WORK/hdr" 2>/dev/null | grep -oE 'queue/item/[0-9]+' | head -n 1 || true)
if [[ ! "$CODE" =~ ^(200|201|302)$ || -z "$Q" ]]; then
  fail "Jenkins refused to start ${SNAPSHOT_JOB} (HTTP ${CODE});" \
       "the Jenkins user needs Job/Build on it"
fi
echo "started ${JOB_SHORT}"
N=""; RES=""; LAST=0
END=$(( $(date +%s) + SNAPSHOT_WAIT_MINUTES * 60 ))
while (( $(date +%s) < END )); do
  if [[ -z "$N" ]]; then
    QJ=$(curl -sf "${JOPTS[@]}" "${URL}/${Q}/api/json" || true)
    if [[ "$(echo "$QJ" | jq -r '.cancelled // false' 2>/dev/null)" == "true" ]]; then
      RES=CANCELLED; break
    fi
    N=$(echo "$QJ" | jq -r '.executable.number // empty' 2>/dev/null || true)
  fi
  if [[ -n "$N" ]]; then
    BJ=$(curl -sf "${JOPTS[@]}" "${JOB}/${N}/api/json?tree=building,result" || true)
    if [[ -n "$BJ" && "$(echo "$BJ" | jq -r '.building')" == "false" ]]; then
      RES=$(echo "$BJ" | jq -r '.result // "?"'); break
    fi
  fi
  if (( $(date +%s) - LAST >= 300 )); then
    LAST=$(date +%s)
    echo "${JOB_SHORT} ${N:+#$N }is ${N:+running}${N:-waiting in the Jenkins queue}..."
  fi
  sleep 30
done
[[ -n "$RES" ]] || RES="NOT FINISHED in ${SNAPSHOT_WAIT_MINUTES} min"

# Its SNAPSHOT-SUMMARY lines go into the run summary, without links.
CON=""
[[ -n "$N" ]] && CON=$(curl -sf "${JOPTS[@]}" "${JOB}/${N}/consoleText" || true)
echo "$CON" | grep -a 'SNAPSHOT-SUMMARY:' | sed -E 's/^.*SNAPSHOT-SUMMARY: ?//' | head -n 200 \
  | nolinks >> "$GITHUB_STEP_SUMMARY" || true
say; say "Jenkins job \`${JOB_SHORT}\` #${N:-?}: **${RES}**"
echo "${JOB_SHORT} #${N:-?}: ${RES}"
if [[ "$RES" != "SUCCESS" ]]; then
  say
  say "The promotion and the tags stay. Fix the cause (the Jenkins console of \`${JOB_SHORT}\`" \
      "has the details), then use **Re-run failed jobs** on this run: only the snapshot runs again."
  echo "ERROR: ${JOB_SHORT} #${N:-?}: ${RES}"
  exit 1
fi
echo "Snapshot ${TAG} published"
