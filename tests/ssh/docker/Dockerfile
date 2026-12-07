# Throw-away Linux OpenSSH server for SecureTerminal's integration tests (tests/unit/ssh_fixture.h, DockerSshd).
#
#  * one unprivileged user `tester`, public-key authentication only (no passwords, no keyboard-interactive)
#  * the authorized key is passed at run time in ST_AUTHORIZED_KEY, so the image holds no key material and
#    every test run uses a freshly generated key
#  * host keys are regenerated on every container start (ST_KEEP_HOST_KEYS=1 keeps them across a restart)
#  * TCP forwarding allowed (local, remote, dynamic), internal-sftp, real bash/vim/less/nano/tmux/htop
#  * agent forwarding off unless ST_ALLOW_AGENT_FORWARDING=1; an ssh client for multi-hop agent tests
#
# The test fixture runs it bound to 127.0.0.1 only. Never publish this container on another interface.
FROM alpine:3.20

# The first RUN line is kept byte-identical across edits so a cached layer can be reused without
# downloading packages again.
RUN apk add --no-cache openssh-server openssh-sftp-server bash vim less nano tmux htop ncurses coreutils  && ssh-keygen -A  && adduser -D -s /bin/bash tester  && passwd -u tester  && mkdir -p /home/tester/.ssh && chmod 700 /home/tester/.ssh

# Phase 9: an OpenSSH client inside the container, so a test can hop from one container to another with a forwarded
# agent. A separate layer, so the cached package layer above stays valid.
RUN apk add --no-cache openssh-client-default

# Phase 10: a Telnet server (busybox telnetd with /bin/login) and socat for the Telnet and raw TCP tests. A separate
# layer, so the cached layers above stay valid.
RUN apk add --no-cache busybox-extras socat

# Phase 10 part 5: lrzsz (sz/rz, sx/rx, sb/rb) for the X/Y/ZMODEM interop tests. Alpine does not package it, so the
# upstream release is downloaded, checked against its published SHA-256 and built here; the build tools are removed
# again. The programs are installed as lsz/lrz/... and linked to the usual names.
RUN apk add --no-cache --virtual .lrzsz-build build-base \
 && wget -q -O /tmp/lrzsz.tar.gz https://ohse.de/uwe/releases/lrzsz-0.12.20.tar.gz \
 && echo "c28b36b14bddb014d9e9c97c52459852f97bd405f89113f30bee45ed92728ff1  /tmp/lrzsz.tar.gz" | sha256sum -c - \
 && tar -xzf /tmp/lrzsz.tar.gz -C /tmp && cd /tmp/lrzsz-0.12.20 \
 && CFLAGS="-O2 -std=gnu89 -Wno-implicit-function-declaration -Wno-implicit-int -Wno-int-conversion -Wno-incompatible-pointer-types" \
    ./configure --prefix=/usr --disable-nls >/dev/null \
 && make >/dev/null && make install >/dev/null \
 && for p in sz rz sb rb sx rx; do ln -sf /usr/bin/l$p /usr/bin/$p; done \
 && cd / && rm -rf /tmp/lrzsz* && apk del .lrzsz-build

COPY sshd_config /etc/ssh/sshd_config
COPY entrypoint.sh /usr/local/bin/entrypoint.sh
RUN chmod 0644 /etc/ssh/sshd_config && chmod 0755 /usr/local/bin/entrypoint.sh \
 && chown -R tester:tester /home/tester

EXPOSE 22
ENTRYPOINT ["/usr/local/bin/entrypoint.sh"]
