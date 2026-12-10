# Manual test checklist (release candidate)

Checks that need hardware, another program or an interactive desktop, and so are not part of the automated suite.
Record for each: date, tester, Windows build, SecureTerminal version (**Help > About SecureTerminal**, *Copy*), result
(pass / fail with details) and, for failures, `securet.log`.

## 1. Serial adapter

Needs a USB-serial adapter (or two connected with a null-modem cable) and a device or a second terminal.

- [ ] **Sessions > New Serial Session...** lists the adapter by its friendly name and COM number.
- [ ] Connect at 9600 and 115200 baud, 8N1: text typed on each side appears on the other.
- [ ] Flow control RTS/CTS and XON/XOFF: a 1 MB paste from the other side arrives complete.
- [ ] **Terminal > Serial Line > Serial: Toggle DTR**, **Serial: Toggle RTS** change the lines (measured on the device
      or with a breakout board); **Serial: Send Break** reaches the device.
- [ ] Unplug the adapter while connected: the pane reports it within about 1 s; plug it in, **Tab > Reconnect** works.
- [ ] Open the port in another program first: "COM*n* is in use by another program", no retry loop.
- [ ] ZMODEM over the serial line to a device or a second PC running `lrzsz`: send and receive a 1 MB file, checksums equal.

## 2. Drop onto Explorer

- [ ] Drag a remote file from the SFTP browser onto an Explorer window and onto the desktop: the file appears, contents
      equal (compare SHA-256); the window stays responsive during a large (100 MB+) file.
- [ ] Drag a folder: the whole tree arrives.
- [ ] Drag files from Explorer onto the SFTP browser: uploaded.

## 3. Real OpenSSH agent and Pageant

- [ ] Start the *OpenSSH Authentication Agent* service, `ssh-add` an Ed25519 and an RSA key; an SSH session with the
      agent method logs in with each (server accepting only that key).
- [ ] Stop the service, run Pageant with the key (PuTTY format): the same session logs in through Pageant.
- [ ] Agent forwarding on: `ssh-add -l` on the server lists the keys; `ssh-add -D` on the server is refused (keys still
      present locally); off: `ssh-add -l` on the server fails.

## 4. TTYPE with a real telnetd

- [ ] Against a telnetd that asks for the terminal type (for example GNU inetutils `telnetd` or a router/switch):
      `echo $TERM` (or the device's equivalent) shows the profile's terminal type; resizing the window updates
      `stty size` (NAWS).
- [ ] The *Not encrypted* strip is shown; a logon action with a saved password asks before sending.

## 5. High-DPI display

On a 150 % / 200 % display and with two monitors at different scaling:

- [ ] Text, cursor and selection are sharp and on the cell grid at 100 %, 150 %, 200 %.
- [ ] Moving the window between monitors re-scales without blur or wrong cell size; splits keep their proportions.
- [ ] Dialogs (Options, About, session editor, host-key prompt) are readable and not clipped.
- [ ] The taskbar and Start menu icons are sharp (the icon has 16-256 px images).

## 6. Defender scan of the installed application

- [ ] Install the MSI. In Windows Security run a *Custom scan* of `%LOCALAPPDATA%\Programs\SecureTerminal`: no
      detections. Start SecureTerminal, open an SSH session, run a ZMODEM transfer: no detections or blocks.
- [ ] If the unsigned build is flagged (earlier test binaries were flagged as `Trojan:Win64/MeduzaStealer.BSA!MTB`, a
      machine-learning false positive), record the detection name and submit the file as a false positive.
- [ ] Uninstall: `%LOCALAPPDATA%\Programs\SecureTerminal` and the Start menu entry are gone, user data remains.
