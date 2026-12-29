# yaoci developer documentation

yaoci is a C11 OCI runtime: a drop-in `runc` for Docker's containerd shim. It
implements `create`, `start`, `state`, `kill` and `delete` against an OCI
bundle. This folder is the developer wiki. Start with the architecture, then
follow the command flows.

New here? Read in this order:

1. [Architecture](architecture.md): the layers, who may call whom, who owns
   what.
2. [Command flows](command-flows.md): what each command does, from `argv` to
   the kernel.
3. [Process creation](process-creation.md): the hard part of CREATE.
4. [State and lifecycle](state.md): what is saved and how it stays correct.

## Index

| Document | What it covers |
|---|---|
| [architecture.md](architecture.md) | Layers, module map, dependency direction, ownership and borrowing rules, concurrency model, process relationships |
| [command-flows.md](command-flows.md) | CREATE, START, STATE, KILL and DELETE call chains with sequence diagrams |
| [interfaces.md](interfaces.md) | Every function declared in a header: inputs, results, ownership, cleanup, errors, concurrency |
| [data-plane.md](data-plane.md) | The `dp_*` boundary and the delivery policy (retry rules) per syscall category |
| [process-creation.md](process-creation.md) | Namespaces, rootfs entry, mounts, devices, terminal, socket descriptor transfer, exec confirmation, descriptor lifetimes |
| [state.md](state.md) | State files, locking, atomic replacement, reconciliation, lifecycle transitions, crash recovery |
| [configuration.md](configuration.md) | How each supported `config.json` field becomes runtime behavior, and what is rejected |
| [errors-and-logging.md](errors-and-logging.md) | Error codes, error detail, exit statuses, log formats, debug capture |
| [testing.md](testing.md) | Unit, user-namespace, real-root, Docker and sanitizer workflows; failure injection |
| [supported-platform.md](supported-platform.md) | Kernel, cgroup and library requirements and the error an old kernel gives |
| [decisions.md](decisions.md) | Agreed decisions, guardrails and the quality bar |

Outside this folder: [README](../README.md) (install and Docker setup),
[CONTRIBUTING](../CONTRIBUTING.md), [CHANGELOG](../CHANGELOG.md) and
[DOCKER_INTEGRATION_FIXES](../DOCKER_INTEGRATION_FIXES.md).

## Keeping these documents true

Documentation changes ship in the same change as the code. The rules are in
[CONTRIBUTING.md](../CONTRIBUTING.md#documentation). Two parts are checked by
`make check-docs` (part of `make check`):

- every function declared in a header appears in [interfaces.md](interfaces.md);
- every relative link in the documentation resolves.

The rest (flows, diagrams, tables) is checked by review. When code and a
document disagree, the code is right and the document is a bug: fix the
document.

The diagrams are [Mermaid](https://mermaid.js.org/). GitHub renders them. In a
plain editor they read as text.
