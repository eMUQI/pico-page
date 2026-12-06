---
name: verify-pico-page
description: Verify Pico Page changes with its existing host tests, command-line tools, headless reader, and authorized device workbench. Use after an implementation or fix, and for reproduction or acceptance work in this repository. This skill does not authorize flashing, deployment, or hardware operations.
---

# Verify Pico Page

The root AGENTS.md verification matrix decides which checks a change needs, and its evidence, credential and authorization rules apply here unchanged. This skill maps each feature to the command that exercises it and fixes the report format.

## Run

1. Record `git rev-parse HEAD` and `git status --short`. For a bug, reproduce the failure first and reuse the same input after the fix.
2. Pick the entries touched by the change from [the feature map](features/README.md). For host checks, confirm with `ctest --test-dir build/host -N` that the selected tests are registered.
3. Run each command through the normal user or CLI route, never through internal state setters. Check the exit code and any JSON verdict separately.
4. Keep the commands, exit codes, logs and outputs in a new directory under `.local/verification/`.
5. Stop only the processes this run started and release their files and serial ports. Record any state left on a test device.

Device paths need a current task authorization and an already identified diagnostic device. Read the [device diagnostics guide](../../../docs/development/device-diagnostics.md) first. This skill never flashes, selects a partition or opens a serial port owned by another process.

## Report

List every applicable layer, using the statuses from the [evidence format](../../../docs/development/acceptance.md#证据格式与样本): `not_run`, `pass_host_only`, `fail`, `blocked`, `pass_hardware`.

| Layer | Status | Evidence or reason |
| --- | --- | --- |
| Documentation and diff checks | | |
| Host CTest (registered count) | | |
| Sanitizer CTest | | |
| Firmware build | | |
| Device workbench scenario | | |
| Physical observation (panel, touch, power) | | |
| KOReader round trip | | |

Fill `Evidence or reason` with the evidence directory, or the missing prerequisite for `not_run` and `blocked`. A layer passes only on its own evidence: host pixels say nothing about the panel, and a fixture says nothing about TF reliability.
