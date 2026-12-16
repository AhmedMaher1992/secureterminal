# Sending text to a session

Paste, buttons and macros send text for you. This page says how fast, what stops it, and what never happens.

## Delays for slow devices

Some devices lose characters when text arrives faster than they read it: serial consoles, boot loaders, switches that take a
configuration line by line. Set how the text is sent in the session editor, on the page *Sending*:

| Setting | Use it when |
|---|---|
| *Delay per character* | single characters get lost (start with 5 ms) |
| *Delay per line* | whole lines get lost or run into each other (start with 100 ms) |
| *Wait before the next line for* | the device shows a prompt when it is ready, for example `router#`. The next line is sent when that text appears. It can be a regular expression |

Without any of these, text is sent as fast as the connection takes it. To give several sessions the same values, select them and
choose *Edit Several Sessions...*; the default session holds the values for new sessions, and for connections that are not saved.

What you type is never delayed.

## While text is being sent

A bar above the terminal says what is being sent, how far it is and what it waits for. **Cancel** stops it. Ctrl+C in the
terminal stops it, too, and is sent at once.

You can type meanwhile. In the middle of a line your keys wait for the end of that line, so they never land inside it.

If the session asks for a password or a code, the rest waits until you have answered.

## What stops it

The rest is thrown away, and the terminal says how much was sent, when

* you cancel it or press Ctrl+C,
* the session is locked,
* the connection ends,
* a file transfer starts in the session,
* the prompt you asked to wait for does not appear in time.

Nothing is sent later: not after unlocking, and not after the session has connected again.

With a delay, a paste of several lines arrives line by line as if you typed it. Programs that can tell a paste from typing (an editor, a
modern shell) see typing then.
