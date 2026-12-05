# Windows 95 through Windows 2000 driver backup and restore

Copy the `Win32` folder as-is. Run from that folder at a Windows command prompt. Quote paths with spaces. On Windows NT 4.0 and Windows 2000, use an administrator account.

~~~bat
WIN32.BAT -backup D:\WINBACK
WIN32.BAT -restore D:\WINBACK
~~~

The x86 tool supports Windows 95, 98, Me, NT 4.0, and 2000. `WIN32.BAK` holds installed driver files, INF files, and driver registry settings. On Windows 9x it also saves startup configuration and directly referenced real-mode drivers. Backup preserves an existing archive.

Restore to the same Windows installation and drive layout. Windows applies queued replacements for in-use files at restart. On Windows 9x, queued replacements require DOS-short filenames. Original installation media may still be needed to install a driver on a different system.

Build with Open Watcom from this folder.

~~~bat
wcl386 -bt=nt -l=nt -3r -os -fe=WIN32DRV.EXE Win32Drv.c Collect.c
~~~
