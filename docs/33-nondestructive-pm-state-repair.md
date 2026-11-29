# Non-destructive PackageManager state repair (2026-11-28)

Context: after deleting a corrupt `/data/system/packages.xml` during the 7.1
bring-up work, Android 11 would no longer boot on the debug 4.14 kernel. The
user refused a userdata wipe, so the following non-destructive route was used.

## Root cause chain

1. `Error parsing compiler stats` -> generated PM state was purged with
   `setuid0 --purge-pm` and the f2fs checkpoint was committed.
2. `There must be exactly one installer; found []`, then
   `There must be exactly one uninstaller; found null`.
   `queryIntentActivitiesInternal(MATCH_SYSTEM_ONLY)` returned no matches.
3. `NullPointerException` in `PackageManagerService.<init>` when reading
   `mRequiredPermissionControllerPackage`.
4. `Unable to find android system package` / `NameNotFoundException: android`.
   Deep research (XDA "need help with android boot sequence", Chinese
   "Android 故障 开机无法启动") confirms this exact symptom is caused by
   corrupted/missing `/data/system/users/userlist.xml` or
   `/data/system/users/0/package-restrictions.xml`.
   Rewriting a minimal `userlist.xml` with `<user id="0" />` finally got PM past
   this point.
5. `Failed parsing settings file: /data/system/users/0/settings_global.xml`
   (binary garbage) -> deleted `settings_*` + `.fallback` files.
6. `RoleControllerManager.initializeRemoteServiceComponentName` NPE and
   `PermissionManagerService.systemReady` NPE: `resolveService()` returned null
   because the role/permission controller package state was broken.
7. `Failed to read roles.xml` -> deleted
   `/data/misc_de/0/apexdata/com.android.permission/roles.xml`.
8. `ProtoParseException` in `SyncStorageEngine.readStatusInfoLocked` -> deleted
   `/data/system/sync/status` and `/data/system/sync/stats`.
9. `BOOT FAILURE starting SmartSenseService`: `AppUsageStatsHistory.readFromParcel`
   tried to allocate ~12.5 GB from a corrupt `/data/system/appUsage.bin` ->
   deleted `appUsage.bin` and `appUsage.bin.tmp`.

## What made the mounts persistent

`boot_414_rootkernel2.img` already contains the Magisk ramdisk. A Magisk
`post-fs-data.d` script applies the bind mounts before zygote starts:

```
/data/adb/post-fs-data.d/zz_bindrepair.sh:
  mount -o bind /data/adb/persist/ontim_fixed.xml \
      /system/etc/permissions/privapp-permissions-com.ontim.cit.xml
  mount -o bind /data/adb/persist/services_patched.jar \
      /system/framework/services.jar
```

All files under `/data` must be followed by `setuid0 --commit-ckpt`, otherwise
f2fs checkpointing rolls them back on the next reboot.

## Patched services.jar

`services.jar` was disassembled with baksmali 2.5.2 and reassembled with smali
2.5.2. Methods patched to return a constant / tolerate null:
- `getRequiredInstallerLPr` -> `com.google.android.packageinstaller`
- `getRequiredUninstallerLPr` -> `com.google.android.packageinstaller`
- `getRequiredPermissionControllerLPr` -> `com.google.android.packageinstaller`
- `getRequiredServicesExtensionPackageLPr` -> `com.google.android.ext.services`
- constructor guard for `getPackageInfo(...).getLongVersionCode()` null
- `getApplicationInfoInternal` / `getPackageInfoInternal`: OR in
  `MATCH_UNINSTALLED_PACKAGES` (`0x2000`)
- `RoleManagerService.<init>`: skip `initializeRemoteServiceComponentName`
- `PermissionManagerService.systemReady`: catch NPE from
  `getSystemService(PermissionControllerManager.class)`
- `PermissionPolicyService.grantOrUpgradeDefaultRuntimePermissionsIfNeeded`:
  catch NPE from `new PermissionControllerManager(...)`, complete the
  `AndroidFuture` with null and skip the 10 s `postDelayed` callback. Without
  the future completion, boot hangs at `StartPermissionPolicyService` and
  RescueParty reboots the device about every 55 s.

- `RescueParty.isDisabled()` forced to `true` to stop the periodic reboot loop
  that was firing before `sys.boot_completed` could be set.

After each jar update, delete
`/data/dalvik-cache/arm64/system@framework@services.jar@classes.dex` and
`...classes.vdex` before rebooting, otherwise ART reuses the old oat.

## Helper actions used

`scripts/host/setuid0.c` gained: `--gen-restrictions` (build
`/data/system/users/0/package-restrictions.xml` with the correct
`<package-restrictions>` root tag from all `<package name=...>` entries and
remove stale backups), `--replace`, `--write`, `--mkdirs`, `--cp`, `--cat`,
`--ls`, `--unlink`, `--commit-ckpt`, `--reboot`.

## Status

Boot progressed from the installer crash to boot phase 500 with no fatal
errors after the above fixes. A final watcher for `sys.boot_completed=1` is
still running. If boot completes, restore the clean Magisk
`boot_perf_magisk.img` via BROM only after asking the user.

## Software BROM trigger research

`adb reboot autodloader` enters Unisoc BootROM (`1782:4d00`) but **erases
splloader**; recovery requires reflashing splloader/uboot from BROM. We have
backups in `D:\AndroidSDKTools\firmware\hawaii_xt2227_fdl\readback\`, but the
physical power+VolDown+cable sequence remains the reliable entry method.
