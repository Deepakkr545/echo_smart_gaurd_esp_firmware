#pragma once
#include <Arduino.h>
#include <BearSSLHelpers.h>

// The device identity: a private key and certificate made on the device, a
// secret identity key known to the owner's phone, and the linked units.
namespace EsgRuntime {
constexpr uint8_t RoleSensor = 1, RoleBuzzer = 2;
extern uint8_t identityKey[32];
struct Peer { char label[16]; uint8_t key[32]; BearSSL::PublicKey *tlsKey; };

bool begin(uint8_t role);
bool ready();
const char *roleName();
const char *certificateFingerprint();
BearSSL::X509List *certificate();
BearSSL::PrivateKey *privateKey();

size_t peerCount();
const Peer *peer(size_t i);
const Peer *peerByLabel(const String &label);

// These write the stored identity. Peer changes take effect after a restart.
int appendPeer(const uint8_t *peerKey, const uint8_t *spki, size_t spkiLen);
bool removePeer(size_t index);
bool replaceIdentityKey(const uint8_t *nextKey);

void printStatus();
} // namespace EsgRuntime
