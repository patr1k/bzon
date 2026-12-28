# Screens of ibzon, driven with --play: -DIBZON=... -DBZON=... -DEDIT=<bytes_edit> -DSRC=... -DWORK=...
# -DZLIB=ON|OFF (whether this build has zlib)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/sub")
set(A "${SRC}/samples/employees.almanac.json")
set(F "${SRC}/fuzz/almanacs/features.almanac.json")

# run(<exit code> <stdout regex> <stderr regex> args...), in ${WORK}
function(run code out_re err_re)
    execute_process(COMMAND "${IBZON}" ${ARGN} WORKING_DIRECTORY "${WORK}"
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc STREQUAL code)
        message(FATAL_ERROR "ibzon ${ARGN}: exit ${rc}, expected ${code}\nstdout: ${out}\nstderr: ${err}")
    endif()
    if(NOT out MATCHES "${out_re}")
        message(FATAL_ERROR "ibzon ${ARGN}: stdout does not match '${out_re}':\n${out}")
    endif()
    if(NOT err MATCHES "${err_re}")
        message(FATAL_ERROR "ibzon ${ARGN}: stderr does not match '${err_re}':\n${err}")
    endif()
endfunction()

function(bzon)
    execute_process(COMMAND "${BZON}" ${ARGN} WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "bzon ${ARGN} failed")
    endif()
endfunction()

bzon(encode -a "${A}" "${SRC}/samples/employees.json" -o e.bzon)
bzon(encode -a "${A}" "${SRC}/samples/employees.json" -o sub/inner.bzon --no-checksum)
bzon(encode -a "${F}" "${SRC}/fuzz/docs/features_full.json" -o full.bzon)
file(WRITE "${WORK}/notes.txt" "not a container\n")

# The file list: folders, and the BZON files of this almanac only.
run(0 "\n almanac  [^\n]*employees\\.almanac\\.json\n folder   [^\n]*\n[^\n]*\n> \\.\\./\n  sub/\n  e\\.bzon +[0-9]+ bytes  W=2  CRC-32\n\n.*\n 1 BZON file for this almanac; 1 for other almanacs not shown\n"
    "^$" "${A}" --play q)
run(0 "\n> inner\\.bzon +[0-9]+ bytes  W=2\n" "^$" "${A}" --play "<down><enter><down>")
run(0 "\n  \\.\\./\n> sub/\n" "^$" "${A}" sub --play "<enter>")
run(0 "\\(no BZON files for this almanac here\\)" "^$" "${SRC}/samples/bios.almanac.json" --play q)

# Open, look around, close.
run(0 "^ ibzon e\\.bzon\n file     [0-9]+ bytes, format version 1, almanac 0x2abb, schema 0xa6a811b0\n widths   offsets W=2, identifiers I=1\n data     not compressed, CRC-32 0x[0-9a-f]+\n check    valid\n /  array, 6 elements, offset table, [0-9]+ bytes at offset 13\n[^\n]*\n> \\[0\\]   object  {1 key}\n"
    "^$" "${A}" --play "<down><down><enter>")
run(0 "\n /0/employee  object, 5 of 5 keys present[^\n]*\n.*\n> name +string  \"Jodi Reyes\"\n.*\n path     /0/employee/name\n schema   string; key 3, required\n payload  10 bytes at offset 42\n stored   not compressed, 10 bytes\n\n 2 of 5\n"
    "^$" "${A}" e.bzon --play "<enter><enter>j")
run(0 "\n /  array, 6 elements.*\n> \\[5\\]   object" "^$" "${A}" e.bzon --play "<enter><enter><left>h<end>")
run(0 "\n folder   .*\n> e\\.bzon " "^$" "${A}" e.bzon --play "<enter>c")
run(0 "\n folder   .*\n> e\\.bzon " "^$" "${A}" e.bzon --play "<left>")

# Every type; compressed values say so.
run(0 "\n  u64 +u64 +18446744073709551615\n.*\n  d +f64 +null\n  color  enum    \"blue\" \\(2\\)\n.*\n  raw    blob    5 bytes  ff 00 72 61 77\n  pos    array   \\[3 elements\\]\n"
    "^$" "${F}" full.bzon --play q --size 100x50)
set(to_data "jjjjjjjjjjjjjjjjj")
if(ZLIB)
    run(0 "\n> data   blob    zlib 14 -> 120 bytes\n.*\n schema   blob, nullable, compress; key 18, optional\n payload  17 bytes at offset [0-9]+\n stored   compressed \\(zlib\\): 14 bytes stored, 120 inflated \\(12%\\)\n"
        "^$" "${F}" full.bzon --play "${to_data}")
    run(0 "\n  text   string  zlib 17 -> 47 bytes  \"hello hello" "^$" "${F}" full.bzon --play "${to_data}")
else()
    run(0 "\n> data   blob    120 bytes  00 01 02.*\n stored   not compressed, 120 bytes \\(the almanac allows compression\\)\n"
        "^$" "${F}" full.bzon --play "${to_data}")
endif()
run(0 "\n /tuple  array, 3 elements, offset table.*\n  \\[0\\]   u8      7\n  \\[1\\]   string  \"seven\"\n> \\[2\\]   bool    null\n.*\n payload  none \\(null\\), at offset [0-9]+\n"
    "^$" "${F}" full.bzon --play "<end>kkkkkkk<enter><end>")
run(0 "\n /pos  array, 3 elements, packed \\(no offset table\\), 12 bytes" "^$" "${F}" full.bzon --play "${to_data}jj<enter>")

# Maps: entries in key order, opened like any container; paths escape their keys.
set(M "${SRC}/tests/data/atlas.almanac.json")
bzon(encode -a "${M}" "${SRC}/tests/data/atlas.json" -o m.bzon)
run(0 "\n> stats +map +{5 entries}\n  textures +map +{3 entries}\n.*\n path     /stats\n schema   map; key 1, required\n"
    "^$" "${M}" m.bzon --play q)
run(0 "\n /stats  map, 5 entries, packed values, [0-9]+ bytes at offset [0-9]+\n.*\n  HP +u16 +65535\n> hp +u16 +100\n  hp2 +u16 +1\n  mp +u16 +30\n.*\n path     /stats/hp\n schema   u16\n payload  2 bytes at offset [0-9]+\n"
    "^$" "${M}" m.bzon --play "<enter>jj")
run(0 "\n /textures  map, 3 entries, value table.*\n> ui/button +blob .*\n path     /textures/ui~1button\n schema   blob, compress\n"
    "^$" "${M}" m.bzon --play "j<enter><end>")
run(0 "\n /sprites/hero  object, 2 of 2 keys present.*\n> x +s16 +-5\n.*\n path     /sprites/hero/x\n schema   s16; key 5, required\n"
    "^$" "${M}" m.bzon --play "jjj<enter>j<enter>")
run(0 "\n /tree/r/k/deep  map, 0 entries, value table.*\n  \\(no entries\\)\n"
    "^$" "${M}" m.bzon --play "jjjj<enter><end><enter><enter><enter>")

# Maps with integer and enum keys: the key is shown, and used in paths, as its text.
set(R "${SRC}/tests/data/registry.almanac.json")
bzon(encode -a "${R}" "${SRC}/tests/data/registry.json" -o r.bzon)
run(0 "\n /entities  map, 4 entries, value table, [0-9]+ bytes at offset [0-9]+\n.*\n  0 +object +{1 key}\n  7 +object +{1 key}\n> 300 +object +{2 keys}\n  4294967295 +object +{2 keys}\n.*\n path     /entities/300\n schema   object\n"
    "^$" "${R}" r.bzon --play "<enter>jj")
run(0 "\n /entities/300  object, 2 of 2 keys present.*\n> hp +u16 +7\n.*\n path     /entities/300/hp\n"
    "^$" "${R}" r.bzon --play "<enter>jj<enter>j")
run(0 "\n /offsets  map, 5 entries, value table.*\n> -128 +string +\"min\"\n  -1 +string +\"neg\"\n.*\n path     /offsets/-128\n"
    "^$" "${R}" r.bzon --play "j<enter>")
run(0 "\n> resist +map +{2 entries}\n.*\n schema   map with enum keys; key 5, optional\n" "^$" "${R}" r.bzon --play "jj")
run(0 "\n /resist  map, 2 entries, packed values.*\n  fire +f32 +1.5\n> poison +f32 +0.5\n.*\n path     /resist/poison\n"
    "^$" "${R}" r.bzon --play "jj<enter>j")

# The value viewer: hex for a blob, text for a string.
run(0 "^ ibzon full\\.bzon\n /data  blob, nullable, compress\n stored   [^\n]*\n[^\n]*\n 00000000  00 01 02 00 01 02 00 01  02 00 01 02 00 01 02 00  \\|\\.+\\|\n.*\n rows 1-8 of 8, 120 bytes\n"
    "^$" "${F}" full.bzon --play "${to_data}<enter>")
run(0 "\n /0/employee/name  string\n.*\n Jodi Reyes\n.*\n lines 1-1 of 1, 10 bytes\n" "^$" "${A}" e.bzon --play "<enter><enter>j<enter>")

# Extracting: the bytes that `bzon get --raw` gives, under the offered or a typed name.
bzon(get -a "${F}" full.bzon /data --raw -o want.bin)
run(0 "\n Write to: full\\.data\\.bin\n enter write  esc cancel\n$" "^$" "${F}" full.bzon --play "${to_data}x")
run(0 "\n nothing written\n" "^$" "${F}" full.bzon --play "${to_data}x<esc>")
if(EXISTS "${WORK}/full.data.bin")
    message(FATAL_ERROR "a cancelled extraction wrote a file")
endif()
run(0 "\n wrote 120 bytes to full\\.data\\.bin\n" "^$" "${F}" full.bzon --play "${to_data}x<enter>")
run(0 "\n wrote 120 bytes to sub/d\\.bin\n" "^$" "${F}" full.bzon
    --play "${to_data}<enter>x<bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs>sub/d.bin<enter>")
foreach(got full.data.bin sub/d.bin)
    file(READ "${WORK}/${got}" x HEX)
    file(READ "${WORK}/want.bin" y HEX)
    if(NOT x STREQUAL y)
        message(FATAL_ERROR "${got} is not the blob")
    endif()
endforeach()
# An existing file is only replaced after a yes.
file(WRITE "${WORK}/full.data.bin" "keep")
run(0 "\n full\\.data\\.bin exists\\. Overwrite it\\? \\(y/n\\)\n" "^$" "${F}" full.bzon --play "${to_data}x<enter>")
run(0 "\n nothing written\n" "^$" "${F}" full.bzon --play "${to_data}x<enter>n")
file(READ "${WORK}/full.data.bin" kept)
if(NOT kept STREQUAL "keep")
    message(FATAL_ERROR "an extraction replaced a file without a yes")
endif()
run(0 "\n wrote 120 bytes to full\\.data\\.bin\n" "^$" "${F}" full.bzon --play "${to_data}x<enter>y")
run(0 "\n error: only strings and blobs can be written to a file\n" "^$" "${F}" full.bzon --play "x")
run(0 "\n error: cannot create nowhere/x: " "^$" "${F}" full.bzon
    --play "${to_data}x<bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs><bs>nowhere/x<enter>")

# A damaged file can still be browsed; the header says what is wrong.
execute_process(COMMAND "${EDIT}" "${WORK}/sub/inner.bzon" set 40 0xff RESULT_VARIABLE rc)
run(0 "\n data     not compressed, no checksum\n check    INVALID: [^\n]* \\(at /0/employee, byte [0-9]+\\)\n" "^$"
    "${A}" sub/inner.bzon --play q)
run(0 "\n error: the container is not valid" "^$" "${A}" sub/inner.bzon --play "v")
run(0 "\n the container is valid\n" "^$" "${A}" e.bzon --play "v")

# Errors before the screen comes up.
run(1 "^$" "full\\.bzon: container is for almanac ID 0xddb1, not 0x2abb" "${A}" full.bzon --play q)
run(1 "^$" "notes\\.txt: not a BZON container" "${A}" notes.txt --play q)
run(1 "^$" "cannot open missing\\.bzon" "${A}" missing.bzon --play q)
run(2 "^$" "needs a terminal" "${A}")
run(2 "^$" "usage: ibzon" )
run(2 "^$" "--play: unknown key <nope>" "${A}" --play "<nope>")
run(2 "^$" "--size needs COLSxROWS" "${A}" --play q --size big)
run(0 "^ibzon needs a window of at least 60 x 20\n" "^$" "${A}" --play q --size 40x10)
run(0 "^ibzon [0-9]" "^$" --version)
