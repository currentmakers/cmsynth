# syxdump

Lists the voices in a Yamaha DX7 `.syx` file (32 voice bulk dump or single
voice dump) and dumps one voice's parameters, using the portable parser in
`src/dx7.c`. Step 4 of the DX7 FM engine plan.

    make
    ./syxdump ../../syx/rom1a.syx       # names and checksum
    ./syxdump ../../syx/rom1a.syx 11    # E.PIANO 1, all parameters

Patch banks go in `syx/` at the repository root, which is git-ignored:
the factory ROM banks are Yamaha's, so they are not distributed here.
