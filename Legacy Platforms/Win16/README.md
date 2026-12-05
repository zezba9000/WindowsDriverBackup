# Windows 1.0 through 3.11 driver backup and restore

Copy the `Win16` folder as-is. Exit Windows and run these commands from the copied folder at a DOS prompt. Use DOS 8.3 paths.

~~~bat
WIN16.BAT -backup D:\WINBACK
WIN16.BAT -restore D:\WINBACK
~~~

`WIN16.BAK` holds DOS startup drivers, the packed Windows 1.x and 2.x driver modules, and Windows 3.x driver files and INI settings, including Workgroups networking. Backup preserves an existing archive. If Windows is installed in a custom directory, set `WINDIR` to that directory before backup. On DOS 2 and 3, `COMSPEC` identifies the shell on the boot drive.

Restore uses the original drives and paths. Restart DOS and then start Windows. Third-party companion files discovered only by an individual driver may need a separate copy.

To rebuild with Open Watcom, run this command in the `Win16` folder.

~~~bat
wcl -0 -bt=dos -ms -os -k8192 -fe=WIN16DRV.EXE Win16Drv.c
~~~
