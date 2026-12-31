# Contributing to Virtual Aero Glass

Thank you for contributing to Virtual Aero Glass. To keep the project
history readable and consistent, please follow the commit message
guidelines below.

## Commit Message Guidelines

### Format

```text
<type>(<scope>): <subject>

<optional body wrapped at ~72 characters>

Signed-off-by: Your Name <your.email@example.com>
```

Omit `(<scope>)` for `docs`, `build`, `ci`, or changes that span more
than three scopes.

### Valid Types

- `feat`: new user-facing or architectural functionality
- `fix`: bug fix
- `perf`: performance improvement without changing behavior
- `refactor`: code restructuring without functional changes
- `style`: formatting, visual polish, or non-functional style changes
- `test`: adding or updating tests
- `chore`: routine maintenance or housekeeping
- `docs`: documentation updates
- `build`: build system or dependency updates
- `ci`: continuous integration workflow changes

### Valid Scopes

Use concise subsystem names matching the affected component(s):

`hvdbt`, `qemu`, `profiles`, `session`, `core`, `ui`, `l10n`, `display`,
`vram`, `express`, `firmware`, `runtime`, `driver`, `viogpu3d`, `viofs`,
`guest`, `dxmt`, `tools`

Prefer a single scope per commit. When a commit spans two or three
subsystems, separate scopes with a comma and no space (for example,
`feat(hvdbt,qemu,profiles): ...`).

### Subject Line

- Use imperative mood ("add ...", "fix ...", "enable ...").
- Start with a lowercase letter and omit any trailing period.
- Keep it at or under 72 characters where practical.
- Write in clear, plain language understandable to users and external
  contributors.

### Body

- Separate the body from the subject with a blank line.
- Wrap lines at roughly 72 characters.
- Explain **what** changed, **why** it was needed, and **how** it was
  verified.

### Sign-Off and Trailers

Every commit must include a Developer Certificate of Origin sign-off
trailer, which Git adds automatically with `git commit -s`:

```text
Signed-off-by: Your Name <your.email@example.com>
```

When a commit has co-authors (including AI coding assistants), include
`Co-Authored-By:` trailers alongside `Signed-off-by:`.

### Examples

```text
docs: add commit message guidelines in CONTRIBUTING.md

Signed-off-by: Your Name <your.email@example.com>
```

```text
fix(hvdbt,qemu): synchronize Hyper-V enlightenment MSRs across QEMU and EL1 handoffs

Windows UEFI bootloaders configure Hyper-V partition MSRs while running
in QEMU TCG before HVDBT takes over in the kernel. Synchronize pending
Hyper-V MSR state across the QEMU/EL1 boundary so VMCALL hypercalls stay
on the native EL1 fast path.

Signed-off-by: Your Name <your.email@example.com>
```

## Windows Driver Versioning

Custom Windows guest driver minor versions are pinned in a single
top-level `"custom_driver_minor"` field in
`Source/vendor/upstream-sources.json` (shared by local builds, PR CI,
and release CI). Bump `"custom_driver_minor"` by `+1` only when Windows
guest driver sources or patches change, and never lower it below a
published release.
