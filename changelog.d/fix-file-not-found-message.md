### Fixes

- A missing host file is now reported as `file "<path>" does not exist`, and a path whose folder is missing as `folder "<folder>" does not exist (for "<path>")`, instead of the .NET runtime's "Could not find file" and "Could not find a part of the path" wording. `save config` into a missing folder and a `savemain` that cannot create its file say so in the same plain style.
