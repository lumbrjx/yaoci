#!/bin/sh
# Real Docker run of yaoci with --userns-remap. Needs sudo; edits and then
# restores /etc/docker/daemon.json. Run it with `make docker-userns-test`.
# It shares its backup files with `make docker-runtime-setup`, so
# `make docker-runtime-restore` also undoes an interrupted run.
#
# It checks that Docker gives yaoci a user namespace with ID mappings and that
# yaoci applies them: container root is a non-zero host user, the mapping is
# visible inside the container, devices work, and cgroup limits still apply.
set -eu

DOCKER=${DOCKER:-docker}
IMAGE=${DOCKER_IMAGE:-alpine:3.20}
NAME=${DOCKER_USERNS_TEST_NAME:-yaoci-userns-test}
CONFIG=${DOCKER_DAEMON_CONFIG:-/etc/docker/daemon.json}
RUNTIME_PATH=$(cd "$(dirname "$0")/.." && pwd)/build/yaoci
BUILD_DIR=$(dirname "$RUNTIME_PATH")
BACKUP=$BUILD_DIR/docker-daemon.json.before-yaoci
ABSENT=$BUILD_DIR/docker-daemon.json.was-absent
CAPTURE=$BUILD_DIR/docker-userns-oci-input.log
LIMIT=67108864
WAIT=60

fail() {
  echo "yaoci userns test: FAIL: $*" >&2
  echo "--- yaoci debug log ---" >&2
  sudo cat "$CAPTURE" >&2 || true
  exit 1
}

restore() {
  result=$?
  trap - EXIT HUP INT TERM
  timeout 10 "$DOCKER" rm --force "$NAME" >/dev/null 2>&1 || true
  if [ -e "$ABSENT" ]; then
    sudo rm -f "$CONFIG" && rm -f "$ABSENT" || result=1
  elif [ -e "$BACKUP" ]; then
    sudo cp --preserve=mode,ownership,timestamps "$BACKUP" "$CONFIG" &&
      sudo rm -f "$BACKUP" || result=1
  fi
  sudo systemctl reset-failed docker.service docker.socket || true
  sudo systemctl restart docker || result=1
  exit "$result"
}

[ -x "$RUNTIME_PATH" ] || { echo "run make build first" >&2; exit 1; }
if [ -e "$BACKUP" ] || [ -e "$ABSENT" ]; then
  echo "a previous backup exists; run: make docker-runtime-restore" >&2
  exit 1
fi
command -v jq >/dev/null || { echo "jq is required" >&2; exit 1; }

sudo rm -f "$CAPTURE"
touch "$CAPTURE"
updated=$(mktemp)
if sudo test -e "$CONFIG"; then
  sudo cp --preserve=mode,ownership,timestamps "$CONFIG" "$BACKUP"
  sudo cat "$CONFIG" >"$updated.in"
else
  : >"$ABSENT"
  echo '{}' >"$updated.in"
fi
trap restore EXIT
trap 'exit 130' HUP INT TERM
jq --arg path "$RUNTIME_PATH" --arg capture "$CAPTURE" \
  '.runtimes = (.runtimes // {}) |
   .runtimes.yaoci = {path: $path, runtimeArgs: ["--yaoci-debug-log", $capture]} |
   ."userns-remap" = "default"' "$updated.in" >"$updated"
sudo install -o root -g root -m 0644 "$updated" "$CONFIG"
rm -f "$updated" "$updated.in"
sudo systemctl reset-failed docker.service docker.socket || true
sudo systemctl restart docker || fail "docker did not restart with userns-remap"

timeout "$WAIT" "$DOCKER" info >/dev/null || fail "docker daemon unavailable"
timeout "$WAIT" "$DOCKER" info --format '{{.SecurityOptions}}' |
  grep -q 'name=userns' || fail "daemon did not enable userns-remap"

base=$(awk -F: '$1 == "dockremap" {print $2; exit}' /etc/subuid)
[ -n "$base" ] || fail "no dockremap range in /etc/subuid"
echo "dockremap host uid base: $base"

# The remapped daemon has its own image store, so the image is pulled again.
timeout 300 "$DOCKER" pull "$IMAGE" >/dev/null || fail "image pull failed"

# 1. Inside the container: uid 0, a real mapping, and working devices.
inside=$(timeout "$WAIT" "$DOCKER" run --rm --runtime=yaoci "$IMAGE" sh -c \
  'echo "uid=$(id -u)"; cat /proc/self/uid_map; cat /proc/self/gid_map;
   echo x >/dev/null && echo devnull-ok;
   test -c /dev/null && test -c /dev/zero && echo devnodes-ok') ||
  fail "docker run through yaoci failed"
echo "$inside"
echo "$inside" | grep -q '^uid=0$' || fail "container user is not uid 0"
echo "$inside" | grep -Eq "^ +0 +$base +65536$" ||
  fail "uid_map is not 0 $base 65536"
echo "$inside" | grep -q devnull-ok || fail "/dev/null is not writable"
echo "$inside" | grep -q devnodes-ok || fail "standard devices are missing"

# 2. From the host: container root is the remapped user, not host root.
timeout "$WAIT" "$DOCKER" run --detach --name "$NAME" --runtime=yaoci \
  --memory="$LIMIT" --pids-limit=16 "$IMAGE" sleep 30 >/dev/null ||
  fail "detached run failed"
pid=$("$DOCKER" inspect --format '{{.State.Pid}}' "$NAME")
[ "$pid" -gt 0 ] || fail "container has no host pid"
owner=$(sudo stat -c %u "/proc/$pid")
[ "$owner" = "$base" ] || fail "host owner of container is $owner, want $base"
sudo grep -Eq "^ +0 +$base +65536$" "/proc/$pid/uid_map" ||
  fail "host view of uid_map is wrong"

# 3. Limits still apply when a user namespace is in use.
cgroup=$(awk -F: '$1 == "0" {print $3}' "/proc/$pid/cgroup")
[ -n "$cgroup" ] || fail "no cgroup for the container"
[ "$(sudo cat "/sys/fs/cgroup$cgroup/memory.max")" = "$LIMIT" ] ||
  fail "memory limit not applied"
[ "$(sudo cat "/sys/fs/cgroup$cgroup/pids.max")" = 16 ] ||
  fail "pids limit not applied"

# 4. Delete works and leaves nothing behind.
timeout "$WAIT" "$DOCKER" rm --force "$NAME" >/dev/null ||
  fail "docker rm failed"
[ ! -d "/proc/$pid" ] || fail "container process survived delete"
[ ! -d "/sys/fs/cgroup$cgroup" ] || fail "cgroup survived delete"

echo "yaoci userns test: PASS"
