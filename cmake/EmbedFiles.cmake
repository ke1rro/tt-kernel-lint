# ttkl_embed_files(<output> <namespace> <header> [<constant> <file>]...)
#
# Writes a C++ source that defines each constant with the contents of a file.
# The header must declare the constants as `extern const llvm::StringLiteral`.
function(ttkl_embed_files output namespace header)
  set(source "#include \"${header}\"\n\nnamespace ${namespace} {\n\n")
  while(ARGN)
    list(POP_FRONT ARGN constant file)
    file(READ "${file}" contents)
    string(APPEND source "constexpr llvm::StringLiteral ${constant}{"
           "R\"ttkl_file(${contents})ttkl_file\"};\n")
    set_property(
      DIRECTORY
      APPEND
      PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
  endwhile()
  string(APPEND source "\n}  // namespace ${namespace}\n")
  file(
    GENERATE
    OUTPUT "${output}"
    CONTENT "${source}")
endfunction()
