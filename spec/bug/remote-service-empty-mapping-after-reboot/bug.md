## user report

alexa kann aktuell die geräte nicht mehr schalten. Kannst du einen fehler in yaha finden, der das erklärt?

## scope

Allow: `remote_service` mapping load lifecycle, rejected command logging, `yaha_remoteserviceclient_main.cpp` loop.
Deny: Lambda function, HTTP adapter contract, start order of systemd units.

## confirmed facts

- last command with reason "Alexa command" in the message store: 2026-12-21 10:14
- yahapi rebooted 2026-12-21 16:17, remotesvc and filestore started in the same second
- daemon.log 16:17:21: `op=reload_mapping reason=filestore_http_failed trigger=startup status=-1`
- no successful load followed until the manual service restart on 2026-12-24 16:22, which logged `reason=success`

## root cause

`RemoteServiceComponent::run()` loaded the mapping exactly once and ignored a failure. FileStore was not listening
yet, so the map stayed empty and every command was answered with 404, without a log line.

## test case

`remote_service_retry_loads_mapping_after_filestore_becomes_available` in
`src/yaha/remote_service/test/remote_service_mapping_retry_test.cpp`: nothing listens during `run()`, the FileStore
mock starts afterwards, the command must succeed after the retry.

## resolution

- `retryMappingLoadIfDue()` repeats the load (1 s, doubling, at most 60 s) until one load succeeds
- rejected commands are logged with `mapping_not_loaded` or `service_not_found`
- live mapping: outdated topics of six devices corrected
- quality gate: `python3 test/run_coverage_clients.py` -> 1183/1183 tests OK, threshold MET
  (`remote_service_component.cpp`: regions 95.45 %, functions 100 %, lines 92.33 %)
- deployed to yahapi 2026-12-25, startup load and rejection log verified there
