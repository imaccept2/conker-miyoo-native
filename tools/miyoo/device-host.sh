#!/bin/sh
# Prints the SSH host alias for the Miyoo: $MIYOO_SSH when set; else conker-miyoo-key (key login on port 2222, started
# after each device boot by tools/miyoo/device-sshd.sh start; reconnects by itself after a Wi-Fi drop) when it
# answers; else conker-miyoo (the password connection). Usage: host=$(tools/miyoo/device-host.sh)
if [ -n "${MIYOO_SSH:-}" ]; then echo "$MIYOO_SSH"
elif ssh -o BatchMode=yes -o ConnectTimeout=5 conker-miyoo-key true 2>/dev/null; then echo conker-miyoo-key
else echo conker-miyoo
fi
