set pagination off
set confirm off
set breakpoint pending on
set print thread-events off
break *nl_os_alloc_chunk if $rcx >= 33554432
commands
silent
printf "AUDIT_RAW bytes=%llu caller=%p\n", $rcx, *(void**)$rsp
info symbol *(void**)$rsp
continue
end
break *nl_os_reserve_chunk if $rcx >= 33554432
commands
silent
printf "AUDIT_RESERVE bytes=%llu caller=%p\n", $rcx, *(void**)$rsp
info symbol *(void**)$rsp
continue
end
run
