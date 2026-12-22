# Station Studio reliability checks

## Core regression tests

From the repository root, run the platform-independent scheduler tests:

```sh
cd plugins/station-studio
g++ -std=c++17 -Wall -Wextra -Wpedantic -Icore tests/test-station-core.cpp core/station-schedule.cpp core/scheduler-engine.cpp -o /tmp/station-core-tests
/tmp/station-core-tests
```

## Desktop integration checklist

Use a disposable OBS profile/scene collection and a test account, not a production channel.

- Schedule a file, an existing scene and a network input. Verify transitions, date exceptions, partial overlaps and overnight slots in the 15/30/60-minute grid.
- Insert a short program inside a looping file slot. Verify recovery at the elapsed schedule position (media seek is asynchronous and dependent on the input).
- Remove a scheduled file, delete a fallback scene, and leave a gap. Verify the built-in emergency color scene takes over. Confirm it is replaced when a valid slot starts.
- Rename an existing scheduled scene or source after saving. Verify selection survives by UUID. Verify deleting a source does not accidentally play a new source with the same name.
- Add several media files to the catalog, reopen OBS, schedule an imported file, remove the catalog reference and verify the original media remains on disk.
- Enable restoration explicitly, start a test output, interrupt it, and verify retries. Stop the output manually and ensure it is not restored. Restart OBS and verify only previously requested outputs return.
- For unattended restoration configure STATION_SRT_PASSPHRASE, STATION_YOUTUBE_KEY and STATION_FACEBOOK_KEY in the process launch environment or enter credentials each session. Confirm station.json and station.json.bak omit these fields after saving; URL fields must not contain secrets. Back up configuration separately before upgrading; old external backups may still contain credentials.
- Make a protected SRT output lose its key and confirm it refuses to start rather than silently switching to unencrypted SRT.
- Test receiver, web, YouTube and Facebook simultaneously on supported hardware; verify HLS is local-only by default and user can explicitly enable LAN access.
- Run the same checks on Windows, macOS and Linux before releasing for 24/7 production.

The core tests do not require Qt or libobs. They do not replace desktop integration tests, live network tests, or a long-running soak test.

## Control room and daily rundown

- Open Station Studio and verify the clock, automation mode, actual current scene/programme, countdown and programme progress; manual mode must hide scheduled progress.
- On the daily rundown choose a date with a dated insert inside a regular slot, a gap, and overnight content. Verify the table covers 00:00–24:00 exactly once with the actual scheduling priority; double-click a program to edit or a gap to add a dated slot.
- Verify all four output states update without opening settings; start, reconnect and stop test destinations. Confirm byte/dropped-frame counts and activity changes, and that Clear Log only clears the current session log.
- Test library search by name and path, and verify a hidden selection cannot be accidentally removed or scheduled.
- Check both Arabic RTL and English LTR at narrow and wide dock widths; use the active OBS theme.

- In the media sequence dialog reorder media items, enter planned time allocations, and schedule across midnight. An invalid allocation or missing file must not add any slots. A file that ends before its allocated time follows the normal fallback behavior; the next scheduled file starts at its assigned time. The sequence is saved as regular dated schedule entries, not as a reusable playlist object.
