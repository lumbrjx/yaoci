# yaoci

yaoci is a C implementation of an OCI runtime engine. It is intended as a
runc-compatible runtime binary that Docker's runc containerd shim can invoke.
The project is currently a small, buildable foundation; the runtime
implementation will grow under src/ and its public interfaces under include/.

## Quick start

Install [libocispec](https://github.com/containers/libocispec) first. yaoci
uses its generated OCI-spec parser to load bundle `config.json` files; the
library must be available as the `ocispec` pkg-config package. The systemd
development package must also provide the `libsystemd` pkg-config package for
the native transient-scope cgroup backend. The libseccomp development package
must provide the `libseccomp` pkg-config package for syscall-filter support.

```sh
git clone https://github.com/containers/libocispec.git
cd libocispec
./autogen.sh && ./configure && make && sudo make install
```

```sh
make build
./build/yaoci create --bundle /path/to/bundle container-id
make check
```

For a nonstandard installation, point pkg-config at its metadata before
building, for example `PKG_CONFIG_PATH=/opt/lib/pkgconfig make build`.

`make test` runs every test: syntax and boundary checks, the unit tests, the
suite under a user namespace and as real root, and the Docker lifecycles with and
without `userns-remap`. It needs `sudo` and Docker. Use `make check` for the
quick, unprivileged subset.

Useful development targets include `make check`, `make debug`, `make release`,
`make asan`, `make format`, and `make clean`. Run `make help` for the complete
list.

## Layout

```
include/yaoci/  Public headers
src/            Runtime and CLI implementation
tests/          Unit tests
build/          Generated binaries and object files (ignored)
docs/           Design notes and OCI-spec research
scripts/        Development and packaging helpers
```

## Docker integration

After installing yaoci in a stable location, register it as Docker's
alternative runc-compatible runtime:

```json
{
  "runtimes": {
    "yaoci": {
      "path": "/usr/local/bin/yaoci"
    }
  }
}
```

Place this in Docker's daemon.json, restart Docker, then select it with:

```sh
docker run --runtime=yaoci …
```

This does not mean Docker invokes yaoci with docker run arguments. Its
containerd shim invokes the OCI-runtime commands (create, start, state, kill,
and delete) against OCI bundles.

## Docker integration test

Run the transactional Docker test:

```sh
make docker-test
```

The target temporarily registers the built `yaoci` binary in
`/etc/docker/daemon.json`, restarts Docker, and requires a complete
create/start/state/kill/delete lifecycle for a small Alpine container. The test
starts Alpine's `/bin/busybox`, checks the container's running state and a known
output marker, stops and removes it through Docker, and confirms that Docker
invoked every corresponding yaoci command. Checking `/etc/alpine-release` and
an image executable ensures that a normal non-Alpine host cannot satisfy the
rootfs test accidentally.

The test fails when any lifecycle stage is incomplete; Docker failure is not
treated as success. Restoration runs even if the test fails or is interrupted,
and the exact prior daemon configuration is installed before Docker is
restarted. Docker operations have bounded timeouts so a stuck runtime cannot
leave the test waiting indefinitely.

The target prints and preserves `build/docker-oci-input.log`, which records
the complete argv Docker passed to yaoci and the serialized OCI configuration.

For manual testing, use `make docker-runtime-setup`, run Docker commands, and
finish with `make docker-runtime-restore`. The setup target refuses to replace
an existing saved configuration, protecting the original Docker state.

Override the registered runtime name or image if needed:

```sh
make docker-test DOCKER_RUNTIME=my-yaoci DOCKER_IMAGE=busybox:1.36 \
  DOCKER_TEST_PROGRAM=/bin/busybox
```
