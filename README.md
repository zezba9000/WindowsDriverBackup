# Windows Driver Backup
* Backup / Restore drivers on WinXP - Win11
* Runs on C# .NETFW 2.0 and .NETFW 4.0 for max compatibility
* Simply Saves/Restores from a user specified folder

## DOS driver backup and restore

Copy `DOS.BAT` and `DOSDRV.EXE` from `Legacy Platforms` into the same DOS directory. Use short (8.3) paths at a DOS 4.0 or later prompt, including FreeDOS. The helper uses 16-bit 8086 instructions and needs no DOS extender.

~~~bat
DOS.BAT -backup D:\DOSBACK
DOS.BAT -restore D:\DOSBACK
~~~

Backup creates `DOSDRV.BAK` in the specified directory and preserves any existing archive there. It finds the DOS boot drive and saves its `CONFIG.SYS`, `FDCONFIG.SYS`, `AUTOEXEC.BAT`, and `FDAUTO.BAT` when present. It collects files named by `DEVICE`, `DEVICEHIGH`, `INSTALL`, and `INSTALLHIGH`, plus directly resolvable startup commands and called batch files. Startup command lookup uses the boot root and the running shell's environment and `PATH`. Commands built by batch logic and secondary files opened by individual drivers may need to be saved separately.

Restore writes the archived files back to their original drives and directories, replacing existing copies. Run restore with the same DOS boot drive and drive letters as the original installation. The boot files are restored after the driver files. Restart DOS to load the restored drivers.

To rebuild the helper with Open Watcom, run this from the `Legacy Platforms` directory.

~~~bat
wcl -0 -bt=dos -ms -os -k8192 -fe=DOSDRV.EXE DosDrv.c
~~~
