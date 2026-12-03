# history: the diffs from before the working-copy git history (rounds 1-6), as patches

These were `.diff` files in `docs/wip/` and `patches/aosp/frameworks/libs/binary_translation/`; they are patches now (`patch -p1` / `git apply`
in `frameworks/libs/binary_translation`), moved here unchanged apart from the extension. They are a record, **not a chain**: the three
`binary_translation-*` files are different views of the same lite-translator merge (the hand-merged 0100-0130 tree, the full merge of build 20
against it, and the round-5 delta on build 19), and the `fix-*` ones are test/expectation fixes on those merged trees. Their combined result is the
tree the working-copy series `../0001..0235` starts from (base `e3ca829`, build 22). `patches/apply` does not read this directory.
