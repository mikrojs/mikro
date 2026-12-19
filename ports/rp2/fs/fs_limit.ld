/* Fails the link when the firmware image reaches the LittleFS region
 * (MIK_RP2_FS_OFFSET in rp2_fs.h). Passed to ld as an implicit script. */
ASSERT(__flash_binary_end <= ORIGIN(FLASH) + 0x280000, "firmware image overlaps the filesystem region")
