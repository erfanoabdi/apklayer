# Encrypted instance data

`apklayer --instance ID encrypt enable [--remove-plaintext] | unlock | lock | status | disable | remove-plaintext` (cli/encrypt.cpp).

- Approach: gocryptfs (FUSE, user space, `apt install gocryptfs fuse3`), no root. Chosen over fscrypt (needs a supporting file system and root to enable),
  eCryptfs (unmaintained) and LUKS/loop (root). File contents and file names are encrypted.
- Layout: `<instance root>/.enc/cipher` is the backing directory, `.enc/plain` the mount point; `app-data`, `storage` and `data` of the instance root
  become symlinks into the mount (the rest of the root, accounts.json and so on, stays plain).
- Passphrase: one line on stdin (no echo, asked twice on a terminal when enabling); it reaches gocryptfs through a pipe on fd 3 (`-passfile /dev/fd/3`),
  never as an argument or in the environment, and is never logged. gocryptfs' master key is not printed (`-q`, stdout dropped).
- `enable` stops the instance, copies the three directories into the volume, verifies with `diff -r`, and only then moves the originals aside as
  `app-data.plaintext` etc. The plaintext is never deleted unless you pass `--remove-plaintext` (or run `encrypt remove-plaintext` later).
- `lock` stops the instance and unmounts. While locked, `run`, `open`, `install`, `hub`, `stack`, `clear-data` and the other commands that start things
  fail with "instance X is locked"; `status`, `list`, `stop` and the like work and create nothing.
- `disable` (needs `unlock`) copies the data back out, verifies, unmounts and renames `.enc` to `.enc.disabled` (the ciphertext is kept).
- Not done: keyring (secret-service) or credentials-hub storage of the passphrase; unlocking at login for always-on instances; the mount is made in the
  CLI's session, so a sandboxed apklayerd with its own mount namespace is not covered.
