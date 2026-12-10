# Telnet, serial and raw TCP

## Telnet and raw TCP: not encrypted

Telnet and raw TCP send everything in clear text, passwords included: anyone on the network path can read them. Every
such pane shows a permanent *Not encrypted* strip. Before a saved password is sent over such a connection (by a logon
action or a macro), SecureTerminal asks, and "Don't send" is the default. Prefer SSH wherever the device supports it.

* **Telnet** negotiates terminal type, window size and binary mode with the server. **Sessions > New Telnet Session...**,
  or Quick Connect with the Telnet protocol.
* **Raw TCP** connects to a port and passes bytes as they are (devices, test services). Options: what Enter sends (CR,
  CR LF or LF) and whether received LF becomes CR LF.

## Serial ports

**Sessions > New Serial Session...** lists the COM ports Windows knows, with their names (for example *USB Serial Port
(COM3)*). Set speed, data bits, parity, stop bits and flow control (none, RTS/CTS, XON/XOFF) to match the device.

While connected, **Terminal > Serial Line** toggles DTR and RTS and sends a break:
**Terminal > Serial Line > Serial: Toggle DTR**, **Terminal > Serial Line > Serial: Toggle RTS**,
**Terminal > Serial Line > Serial: Send Break**. Unplugging the adapter ends the connection with a message; plugging it
back in and choosing **Tab > Reconnect** continues. "COM3 is in use by another program" means another application has
the port open.
