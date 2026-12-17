#pragma once
#include <Arduino.h>
#include <BearSSLHelpers.h>
#include <memory>

// The device identity: a private key and certificate made on the device, a
// secret device key known to the phones of the account, and the linked units.
namespace EsgRuntime {
constexpr uint8_t RoleSensor = 1, RoleBuzzer = 2;
extern uint8_t identityKey[32];
struct Peer { char label[16]; uint8_t key[32]; };

bool begin(uint8_t role);
bool ready();
const char *roleName();
const char *certificateFingerprint();
BearSSL::X509List *certificate();
BearSSL::PrivateKey *privateKey();

size_t peerCount();
const Peer *peer(size_t i);
const Peer *peerByLabel(const String &label);
// Certificate key of a linked unit, read from flash when it is needed.
std::unique_ptr<BearSSL::PublicKey> peerPublicKey(size_t i);

// These write the stored identity. Peer changes take effect after a restart.
int appendPeer(const uint8_t *peerKey, const uint8_t *spki, size_t spkiLen);
bool removePeer(size_t index);

// P-256: a = x*a + y*b, or x*a + y*generator without b. False for a bad point.
bool curveSum(uint8_t *a, const uint8_t *b, const uint8_t *x, size_t xSize, const uint8_t *y);

void printStatus();
} // namespace EsgRuntime
