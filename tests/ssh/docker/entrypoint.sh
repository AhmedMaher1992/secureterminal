#!/bin/sh
# Installs the run-time authorized key, regenerates the host keys (unless kept) and runs sshd in the foreground.
set -eu
if [ -z "${ST_AUTHORIZED_KEY:-}" ]; then
    echo "ST_AUTHORIZED_KEY is not set" >&2
    exit 64
fi
printf '%s\n' "$ST_AUTHORIZED_KEY" > /home/tester/.ssh/authorized_keys
chown tester:tester /home/tester/.ssh/authorized_keys
chmod 600 /home/tester/.ssh/authorized_keys
# ST_KEEP_HOST_KEYS=1 keeps the keys of a previous start of this container (reconnect tests restart it); otherwise
# every start presents new host keys.
if [ "${ST_KEEP_HOST_KEYS:-0}" != "1" ] || [ ! -f /etc/ssh/ssh_host_ed25519_key.generated ]; then
    rm -f /etc/ssh/ssh_host_*
    ssh-keygen -A >/dev/null
    touch /etc/ssh/ssh_host_ed25519_key.generated
fi
exec /usr/sbin/sshd -D -e
