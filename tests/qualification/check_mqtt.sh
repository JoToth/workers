#!/usr/bin/env bash
# Real broker qualification. Skips are not passes. No sudo/system changes.
set -euo pipefail
build=${1:?usage: check_mqtt.sh BUILD_DIR [LOG_FILE]}
log=${2:-u09-mqtt-qualification.log}
set +e
ctest --test-dir "$build" -R '^workers_(mqtt_options|managed_mqtt_(plain|tls|bad-host|bad-auth|cgroup))$' --output-on-failure --no-tests=error 2>&1 | tee "$log"
rc=${PIPESTATUS[0]}
set -e
if [[ $rc -ne 0 ]] || grep -Eq 'Skipped|Not Run|\*\*\*Failed' "$log" || ! grep -Eq '100% tests passed, 0 tests failed out of 6' "$log"; then
    echo 'U09 MQTT QUALIFICATION FAILED / UNQUALIFIED' | tee -a "$log"
    exit 1
fi
echo 'U09 MQTT QUALIFICATION PASSED (options, broker, TLS, negative authentication and threaded cgroup)' | tee -a "$log"
