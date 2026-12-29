# Security policy

yaoci is an **alpha** container runtime that runs as root. It has had no
security audit and is not recommended for production use. There is no released
version yet; the `main` branch is the only supported code.

## Reporting a vulnerability

Please do **not** open a public issue for a security problem.

Use GitHub's private report instead: open the **Security** tab of this
repository and choose **Report a vulnerability**. Only the maintainer can see
it.

Helpful details:

- what an attacker can do (for example, read or write outside the container's
  rootfs, gain privileges, or leave a process running after `delete`);
- the `config.json` or command that triggers it, and the kernel version;
- the commit you tested.

yaoci is maintained by one person, so there is no guaranteed response time. A
report is read, and you will get an answer as soon as possible.

## What counts

The most useful reports are about a container escaping its limits: leaving its
rootfs or mount namespace, gaining capabilities or privileges it was not given,
getting around a cgroup limit or the device policy, tampering with another
container's state, or signalling a process that is not its own.

Bugs that need an attacker who already controls the runtime's command line, the
state directory or the bundle's `config.json` as root are not vulnerabilities;
those are trusted inputs. A bundle whose settings yaoci cannot enforce should be
**rejected**, so a case where it is accepted and then ignored is a bug worth
reporting.
