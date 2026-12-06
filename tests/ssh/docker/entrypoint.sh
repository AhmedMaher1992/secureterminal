#!/bin/sh
# Installs the run-time authorized key, regenerates the host keys and runs sshd in the foreground.
set -eu
if [ -z "${ST_AUTHORIZED_KEY:-}" ]; then
    echo "ST_AUTHORIZED_KEY is not set" >&2
    exit 64
fi
printf '%s\n' "$ST_AUTHORIZED_KEY" > /home/tester/.ssh/authorized_keys
chown tester:tester /home/tester/.ssh/authorized_keys
chmod 600 /home/tester/.ssh/authorized_keys
rm -f /etc/ssh/ssh_host_*
ssh-keygen -A >/dev/null
exec /usr/sbin/sshd -D -e
