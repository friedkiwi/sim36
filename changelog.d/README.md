# Changelog fragments

Every pull request that changes something a user, packager or contributor
would notice adds **one** fragment here, named after its branch:
`changelog.d/<branch-name>.md` (slashes become dashes, e.g.
`fix/build-ci` -> `fix-build-ci.md`).  Fragments never conflict with one
another, which is the point: nobody edits `CHANGELOG.md` in a pull request.

A fragment uses only these headings, in this order, and leaves out any it does
not need:

```markdown
### Features
- One entry per new capability, in plain prose: what a user can now do.

### Fixes
- One entry per user-visible fix, in plain prose: what was wrong, as the user saw it.

### Changes
- One entry per change in behaviour, options, messages or defaults.

### Build
- Build system, CI, packaging and dependency changes.

### Testing
- New or changed tests and gates.
```

Entries are single `- ` bullets (continuation lines are indented by two
spaces).  Write them for someone reading the release notes, not the diff.

At release time the maintainer gathers the fragments into `CHANGELOG.md` and
deletes them:

```sh
scripts/changelog.sh 0.5.0        # writes CHANGELOG.md, removes the fragments
scripts/changelog.sh 0.5.0 --dry-run   # prints the new section only
```

The version must match `version-string` in `vcpkg.json`, which is the single
source of truth for the version (CMake reads it; `sim36 --version` prints it).
The release workflow publishes the tag's `CHANGELOG.md` section as the
GitHub release notes.
