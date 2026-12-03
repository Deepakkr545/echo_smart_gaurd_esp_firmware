#pragma once
#include <Arduino.h>
#include <BearSSLHelpers.h>
namespace EsgRuntime {
extern uint8_t identityKey[32];
struct Peer { char label[16]; uint8_t key[32]; BearSSL::PublicKey *tlsKey; };
size_t peerCount();
const Peer *peer(size_t i);
const Peer *peerByLabel(const String &label);
BearSSL::X509List *certificate();
BearSSL::PrivateKey *privateKey();
bool begin();
bool ready();
void printStatus();
void service();
}
