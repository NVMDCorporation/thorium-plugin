# cmake -DIN=lenses.txt -DOUT=stripped.txt -P strip_refs.cmake
# Removes comments and the reference column before the library ships.
file(READ "${IN}" t)
string(REGEX REPLACE "#[^\n]*\n" "" t "${t}")
string(REGEX REPLACE "(\n[^@|\n][^|\n]*\\|[^|\n]*\\|[^|\n]*\\|[^|\n]*\\|[^|\n]*)\\|[^\n]*" "\\1" t "\n${t}")
string(REGEX REPLACE "(\n@[mwf][^|\n]*\\|[^|\n]*)\\|[^\n]*" "\\1" t "${t}")
string(REGEX REPLACE "\n\n+" "\n" t "${t}")
file(WRITE "${OUT}" "${t}")
