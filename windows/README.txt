wincan for Windows
==================

wincan.exe is one file with no dependency: it needs only what Windows has.  install.ps1 puts it in a folder
of its own, adds the Start Menu entry and Win+R, and sets up the encrypted connection to a candle server.

You do not need the installer: run wincan.exe.  The first time it asks where the candles come from (the server's address,
https://HOST:8766), offers to make this computer's key (one Yes or No) and puts the command for the server's administrator
on the clipboard.  The installer below adds the Start Menu entry and Win+R, and can do the same things up front.

Install (PowerShell, no administrator rights needed):

    powershell -ExecutionPolicy Bypass -File install.ps1 -Server https://HOST:8766 -ServerPin SHA256:... -Launch

or double-click install.cmd (it asks nothing: give the options on its command line).  -Server and -ServerPin are
what the server's administrator tells you (candled --fingerprint prints the pin).  The installer makes this
computer's key (an ECDSA P-256 certificate in your personal certificate store, not exportable) and prints its
fingerprint; the administrator authorizes it with   candled --authorize SHA256:...   and wincan connects.

A server reached through a box that has only sshd (the light link): the person who runs the server gives you a key file.  Then

    powershell -ExecutionPolicy Bypass -File install.ps1 -LightKey laptop.key -Launch

takes the key (and the server's address, which is in the file) and deletes the file.  Without the installer:  wincan --light-import laptop.key

Other options: -InstallDir, -SettingsDir, -Desktop, -Startup, -NoKey, -StopRunning, -Launch, -DryRun (say what would be done).
Remove it with uninstall.ps1 (-Purge also removes the settings, the trade log and the key).

For a server on the same computer in plain HTTP (a quick test), -Server 127.0.0.1:8766 needs no key.
Settings: %APPDATA%\wincan\wincan.ini.  The manual pages (wincan.1, wincan.5, candled.8) are in the source.
