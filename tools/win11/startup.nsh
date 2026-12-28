@echo -off
# The firmware runs this when it finds nothing to boot: start Windows setup from whichever CD has it, without "press any key"
for %i in fs0 fs1 fs2 fs3 fs4
  if exist %i:\efi\microsoft\boot\cdboot_noprompt.efi then
    %i:\efi\microsoft\boot\cdboot_noprompt.efi
  endif
endfor
