# yaoci

yaoci is a C11 implementation of an OCI runtime: a drop-in `runc` for Docker's
containerd shim. It implements `create`, `start`, `state`, `kill` and `delete`
against an OCI bundle, with namespaces (including user namespaces and rootless
mode), cgroup v2 limits, seccomp, capabilities, lifecycle hooks and a cgroup
device policy.

**Status: alpha.** It runs real Docker containers, but it has had no security
audit and is not recommended for production. Several OCI features are not
supported yet (AppArmor, SELinux, mount and time namespace joins, rootless
multi-ID mappings). A bundle that asks for something yaoci cannot enforce is
**rejected**, never run without it. See
[what is supported](docs/configuration.md) and the
[known limits](CHANGELOG.md#known-limits).

## Supported platform

- Linux **5.12 or later** (needs `openat2`, `mount_setattr` and pidfds), tested
  on x86_64.
- **cgroup v2** (unified hierarchy) for resource limits and the device policy.
- A too-old kernel makes `create` fail with
  `yaoci: create: kernel too old: yaoci needs Linux 5.12 or later` and exit
  status 125, before anything is created.

Details, optional features and what else is needed:
[docs/supported-platform.md](docs/supported-platform.md).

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

Useful development targets include `make check`, `make check-docs`,
`make debug`, `make release`, `make asan`, `make format`, and `make clean`. Run `make help` for the complete
list.

## Documentation

The developer documentation is in [docs/](docs/README.md):

- [Architecture](docs/architecture.md) and [command flows](docs/command-flows.md)
- [Process creation](docs/process-creation.md), [state](docs/state.md) and the
  [data plane](docs/data-plane.md)
- [Configuration](docs/configuration.md): which `config.json` fields work
- [Interface reference](docs/interfaces.md), [errors and logging](docs/errors-and-logging.md)
  and [testing](docs/testing.md)

To contribute, read [CONTRIBUTING.md](CONTRIBUTING.md). Changes are listed in
[CHANGELOG.md](CHANGELOG.md). To report a vulnerability, see
[SECURITY.md](SECURITY.md).

## Layout

```
include/yaoci/  Public headers
src/            Runtime and CLI implementation
tests/          Unit tests
build/          Generated binaries and object files (ignored)
docs/           Developer documentation
scripts/        Development helpers and checks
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

## License

MIT. See [LICENSE](LICENSE).
