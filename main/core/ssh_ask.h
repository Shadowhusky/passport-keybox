#pragma once
// What a computer wants signed with the badge's SSH key, read from the bytes themselves: the screen must not repeat a claim.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SSH_POINT = 65, SSH_BLOB = 104 };            // a P-256 public key: the bare point; as OpenSSH writes it
enum { SSH_UNKNOWN, SSH_LOGIN, SSH_NOTE };          // log in somewhere; sign a file or a Git commit

typedef struct {
    int kind;
    char name[40];                                  // the user to log in as, or what the signature is for ("git", "file")
    bool bound;                                     // the bytes name the host key
    uint8_t host[32];                               // its SHA-256
} ssh_ask_t;

int  ssh_ask_read(const uint8_t *d, size_t n, const uint8_t point[SSH_POINT], ssh_ask_t *out);   // returns the kind
void ssh_key_blob(const uint8_t point[SSH_POINT], uint8_t out[SSH_BLOB]);

void ssh_fingerprint(const uint8_t hash[32], char out[44]);    // as ssh-keygen shows it, without "SHA256:"

// The picture ssh-keygen draws of a key: a walk over a field, `steps` of its 128 steps. Each cell counts its visits.
enum { SSH_ART_W = 17, SSH_ART_H = 9, SSH_ART_STEPS = 128 };
typedef struct { uint8_t cell[SSH_ART_H][SSH_ART_W], x, y; } ssh_art_t;
void ssh_art(const uint8_t hash[32], int steps, ssh_art_t *out);
