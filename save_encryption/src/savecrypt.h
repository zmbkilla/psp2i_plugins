/* PSP savedata encryption (GPL-3.0-or-later, see savecrypt.c). */
#ifndef PSP2I_SAVECRYPT_H
#define PSP2I_SAVECRYPT_H

#include <stdint.h>

/* Decrypts a save file; mode 1, 3 or 5 (3 and 5 with the game's key). 0 on success. */
int savecrypt_decrypt(int mode, const uint8_t *file, uint32_t file_len, const uint8_t *key,
                      const uint8_t *expected_hash, uint8_t **out, uint32_t *out_len);
/* Encrypts save data and returns its hash. 0 on success. */
int savecrypt_encrypt(int mode, const uint8_t *plain, uint32_t len, const uint8_t *key,
                      uint8_t **out, uint32_t *out_len, uint8_t hash[16]);

/* Writes the save's hashes into PARAM.SFO's SAVEDATA_PARAMS; sfo zero-padded to 16 bytes. */
int savecrypt_sfo_hash(uint8_t *sfo, uint32_t sfo_size, uint32_t params_off, int mode);

#endif
