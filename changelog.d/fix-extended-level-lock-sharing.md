### Fixes
- Two jobs can hold a resource at extended level 1 together (SVC 21, SA21-9436 3-107). The second was refused, so
  printing a document from DisplayWrite/36's Work with Documents stopped at TXT-0019, folder in use.

### Testing
- `resource_svcs` checks which levels share with a level 1 and an extended level 1 owner.
