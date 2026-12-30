# cmake -DOUT=file.cpp -DVAR=name -DIN="a;b" [-DSTRIP_REF=1] -P embed.cmake
# Turns text files into one zero-terminated C string (as bytes, because MSVC
# limits string literals). STRIP_REF drops the private reference column.
set(all "")
string(REPLACE "|" ";" IN "${IN}")
foreach(f ${IN})
  file(READ "${f}" hex HEX)
  string(APPEND all "${hex}")
endforeach()
string(REGEX REPLACE "(..)" "0x\\1," all "${all}")
string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n" all "${all}")
file(WRITE "${OUT}" "static const unsigned char data[] = {\n${all}0};\nextern const char* const ${VAR};\nconst char* const ${VAR} = reinterpret_cast<const char*>(data);\n")
