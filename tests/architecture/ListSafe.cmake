# Makes text safe to hold in a CMake list.
# The characters a list reads are spelled out.
# Arguments: the text, then the variable for the result.
function(list_safe_text text out)
    string(REPLACE "\r" "" text "${text}")
    string(REPLACE ";" "<semi>" text "${text}")
    string(REPLACE "[" "<lb>" text "${text}")
    string(REPLACE "]" "<rb>" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
