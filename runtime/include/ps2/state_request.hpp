#pragma once

namespace ps2 {

namespace state {
class Stream;
}

// Queue a state operation from the UI thread. It runs after generated code has
// unwound, on the emulation thread. Only one request may be outstanding.
// The completion callback also runs on the emulation thread.
bool request_state_operation(bool loading, const char *path, void (*complete)(bool loading, bool success));

// The same for saving to a stream, which is written on the emulation thread.
bool request_state_save(state::Stream &to, void (*complete)(bool loading, bool success));

}
