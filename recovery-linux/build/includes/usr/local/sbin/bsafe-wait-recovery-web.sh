#!/bin/sh
# Run as root from lightdm.service ExecStartPre. bsafe-recovery-web uses Type=simple, so systemd can
# mark the unit active before Python has called bind() on 127.0.0.1:8765. Wait until the HTTP
# endpoint responds so the X session does not open on a blank root while the port is still closed.
set +e
# One beat for the interpreter to import and enter main().
sleep 0.15
i=0
while [ "$i" -lt 500 ]; do
  if command -v wget >/dev/null 2>&1; then
    if wget -qO- --timeout=1 "http://127.0.0.1:8765/api/health" >/dev/null 2>&1; then
      exit 0
    fi
  elif command -v curl >/dev/null 2>&1; then
    if curl -fsS --max-time 1 "http://127.0.0.1:8765/api/health" >/dev/null 2>&1; then
      exit 0
    fi
  else
    exit 0
  fi
  i=$((i + 1))
  sleep 0.05
done
exit 0
