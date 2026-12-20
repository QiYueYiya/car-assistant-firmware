#include "Names.h"

const char* acceptName(BydAccept accept)
{
  switch (accept) {
    case BYD_ACCEPT_ACCEPTED: return "accepted";
    case BYD_ACCEPT_BUSY: return "busy";
    case BYD_ACCEPT_QUEUE_FULL: return "queue_full";
    case BYD_ACCEPT_INVALID_ARG: return "invalid_arg";
    case BYD_ACCEPT_NOT_CONFIGURED: return "not_configured";
    default: return "unknown";
  }
}

const char* resultName(BydResult result)
{
  switch (result) {
    case BYD_RESULT_OK: return "ok";
    case BYD_RESULT_FAIL_BEFORE_TX: return "fail_before_tx";
    case BYD_RESULT_TX_NO_ACK: return "tx_no_ack";
    case BYD_RESULT_REJECTED: return "rejected";
    case BYD_RESULT_AUTH_REJECTED: return "auth_rejected";
    case BYD_RESULT_CANCELLED: return "cancelled";
    default: return "unknown";
  }
}

const char* reasonName(BydReason reason)
{
  switch (reason) {
    case BYD_REASON_NONE: return "none";
    case BYD_REASON_INVALID_ACTION: return "invalid_action";
    case BYD_REASON_INVALID_KEY: return "invalid_key";
    case BYD_REASON_NOT_CONFIGURED: return "not_configured";
    case BYD_REASON_QUEUE_FULL: return "queue_full";
    case BYD_REASON_BUSY: return "busy";
    case BYD_REASON_RADIO_BUSY: return "radio_busy";
    case BYD_REASON_CONNECT_FAILED: return "connect_failed";
    case BYD_REASON_CONNECT_TIMEOUT: return "connect_timeout";
    case BYD_REASON_DISCOVER_FAILED: return "discover_failed";
    case BYD_REASON_SUBSCRIBE_FAILED: return "subscribe_failed";
    case BYD_REASON_LINK_UNAVAILABLE: return "link_unavailable";
    case BYD_REASON_DISCONNECT_TIMEOUT: return "disconnect_timeout";
    case BYD_REASON_VERSION_INVALID: return "version_invalid";
    case BYD_REASON_KA_INVALID: return "ka_invalid";
    case BYD_REASON_SEED_INVALID: return "seed_invalid";
    case BYD_REASON_AUTH_WRITE_FAILED: return "auth_write_failed";
    case BYD_REASON_AUTH_TIMEOUT: return "auth_timeout";
    case BYD_REASON_AUTH_REJECTED: return "auth_rejected";
    case BYD_REASON_WRITE_FAILED: return "write_failed";
    case BYD_REASON_NO_ACK: return "no_ack";
    case BYD_REASON_ACK_REJECTED: return "ack_rejected";
    case BYD_REASON_ACK_TIMEOUT: return "ack_timeout";
    case BYD_REASON_STATUS_CONFIRMED: return "status_confirmed";
    case BYD_REASON_STATUS_MISMATCH: return "status_mismatch";
    case BYD_REASON_ACK_ONLY: return "ack_only";
    case BYD_REASON_HOOK_DENIED: return "hook_denied";
    case BYD_REASON_CANCELLED: return "cancelled";
    case BYD_REASON_INVALID_FRAME: return "invalid_frame";
    case BYD_REASON_UNKNOWN: return "unknown";
    default: return "unknown";
  }
}

const char* verdictName(BydLockVerdict verdict)
{
  switch (verdict) {
    case BYD_VERDICT_UNVERIFIED: return "unverified";
    case BYD_VERDICT_MATCH: return "match";
    case BYD_VERDICT_OPPOSITE: return "opposite";
    default: return "unknown";
  }
}

const char* lockStateName(BydLockState state)
{
  switch (state) {
    case BYD_LOCK_UNKNOWN: return "unknown";
    case BYD_LOCK_UNLOCKED: return "unlocked";
    case BYD_LOCK_LOCKED: return "locked";
    default: return "unknown";
  }
}

const char* stateName(BydState state)
{
  switch (state) {
    case BYD_STATE_IDLE: return "idle";
    case BYD_STATE_CONNECTING: return "connecting";
    case BYD_STATE_DISCOVERING: return "discovering";
    case BYD_STATE_SUBSCRIBING: return "subscribing";
    case BYD_STATE_AUTHENTICATING: return "authenticating";
    case BYD_STATE_SENDING: return "sending";
    case BYD_STATE_WAITING_ACK: return "waiting_ack";
    case BYD_STATE_VERIFYING_LOCK: return "verifying_lock";
    case BYD_STATE_SEQUENCE_WAIT: return "sequence_wait";
    case BYD_STATE_RETRY_BACKOFF: return "retry_backoff";
    case BYD_STATE_CLOSING: return "closing";
    default: return "unknown";
  }
}

const char* stageName(BydStage stage)
{
  switch (stage) {
    case BYD_STAGE_IDLE: return "idle";
    case BYD_STAGE_CONNECT: return "connect";
    case BYD_STAGE_DISCOVER: return "discover";
    case BYD_STAGE_SUBSCRIBE: return "subscribe";
    case BYD_STAGE_AUTH: return "auth";
    case BYD_STAGE_SEND: return "send";
    case BYD_STAGE_WAIT_ACK: return "wait_ack";
    case BYD_STAGE_VERIFY: return "verify";
    case BYD_STAGE_SEQUENCE_WAIT: return "sequence_wait";
    case BYD_STAGE_RETRY_BACKOFF: return "retry_backoff";
    case BYD_STAGE_CLOSE: return "close";
    case BYD_STAGE_DONE: return "done";
    default: return "unknown";
  }
}

const char* keyFamilyName(BydKeyFamily family)
{
  switch (family) {
    case BYD_KEY_NONE: return "auto";
    case BYD_KEY_LEGACY: return "legacy";
    case BYD_KEY_DK: return "dk";
    default: return "unknown";
  }
}
