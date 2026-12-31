#include "session.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <climits>

namespace {

// Input frames already include the sender's delay. Adding the receiver's local
// delay converts the raw simulation-frame gap into an error from the desired
// delay-balanced timeline:
//
//     local_frame + local_delay == remote_frame + remote_delay
//
// Therefore a lower-delay peer runs numerically ahead by the delay difference.
// If both peers are still on the same simulation frame, the lower-delay peer is
// reported behind and the existing time-sync pacing advances it toward that
// target. This makes each player's own delay determine how late remote input may
// arrive at that player, rather than imposing their choice on their opponent.
constexpr Frame DelayBalancedAdvantage(Frame current_frame, Frame remote_input_frame,
                                       Frame local_delay)
{
    return current_frame - remote_input_frame + local_delay;
}

} // namespace

Gekko::GameSession::GameSession()
{
	_host = nullptr;
	_started = false;
    _last_saved_frame = GameInput::NULL_FRAME;
	_disconnected_input = nullptr;
    _last_sent_healthcheck = GameInput::NULL_FRAME;
    _runahead_start_frame = GameInput::NULL_FRAME;
    _runahead_frames = 0;
    _max_prediction_window = 0;
    _advance_limit = GameInput::NULL_FRAME;
    _config = GekkoConfig();
}

void Gekko::GameSession::Init(GekkoConfig* config)
{
    _host = nullptr;

    _started = false;

    // get given configs
    std::memcpy(&_config, config, sizeof(GekkoConfig));

    // setup input buffer for the players
    _sync.Init(_config.num_players, _config.input_size);

    // setup message system.
    _msg.Init(_config.num_players, _config.input_size);

    // setup game event system
    _game_events.Init(_config.input_size * _config.num_players);

    // setup state storage
    _storage.Init(_config.input_prediction_window, _config.state_size, _config.limited_saving);
    _max_prediction_window = _config.input_prediction_window;

    // setup disconnected input for disconnected player within the session
    _disconnected_input = std::make_unique<u8[]>(_config.input_size);
    std::memset(_disconnected_input.get(), 0, _config.input_size);

    // we only detect desyncs whenever we are not limited saving for now.
    _config.desync_detection = _config.limited_saving ? false : _config.desync_detection;
}

void Gekko::GameSession::SetRunahead(u8 runahead)
{
    _runahead_frames = runahead;
}

void Gekko::GameSession::SetLocalDelay(i32 player, u8 delay)
{
    for (u32 i = 0; i < _msg.locals.size(); i++) {
        if (_msg.locals[i]->handle == player) {
            _sync.SetLocalDelay(player, delay);
        }
    }
}

bool Gekko::GameSession::SetPredictionWindow(u8 window)
{
    // lockstep sessions have no rollback path to switch into, and limited
    // saving keeps only two states, so only a full-saving rollback session
    // can change its window while running.
    if (window == 0 || IsLockstepActive() || _config.limited_saving) {
        return false;
    }

    // a larger window lets predictions run further ahead, so rollbacks can
    // reach further back. the storage has to hold those states before any
    // prediction can use the extra frames.
    if (window > _max_prediction_window) {
        if (!_storage.Grow(window)) {
            return false;
        }
        _max_prediction_window = window;
    }

    // a smaller window only stops new predictions early. predictions already
    // made under the old window still roll back from the storage kept above.
    _config.input_prediction_window = window;
    for (auto& remote : _msg.remotes) {
        _sync.SetInputPredictionWindow(remote->handle, window);
    }
    return true;
}

void Gekko::GameSession::SetNetAdapter(GekkoNetAdapter* adapter)
{
    _host = adapter;
}

i32 Gekko::GameSession::AddActor(GekkoPlayerType type, GekkoNetAddress* addr)
{
    const i32 ERR = -1;
    std::unique_ptr<NetAddress> address;

    if (addr) {
        address = std::make_unique<NetAddress>(addr->data, addr->size);
    }

    if (type == GekkoSpectator) {
        if (_msg.spectators.size() >= _config.max_spectators) {
            return ERR;
        }

        u32 new_handle = _config.num_players + (u32)_msg.spectators.size();
        _msg.spectators.push_back(std::make_unique<Player>(new_handle, type, address.get()));

        return new_handle;
    }
    else {
        if (_started || _msg.locals.size() + _msg.remotes.size() >= _config.num_players) {
            return ERR;
        }

        u32 new_handle = (u32)(_msg.locals.size() + _msg.remotes.size());

        if (type == GekkoLocalPlayer) {
            _msg.locals.push_back(std::make_unique<Player>(new_handle, type, address.get()));
        }
        else {
            // require an address when specifing a remote player
            if (addr == nullptr) {
                return ERR;
            }

            _msg.remotes.push_back(std::make_unique<Player>(new_handle, type, address.get()));
            _sync.SetInputPredictionWindow(new_handle, _config.input_prediction_window);
        }

        return new_handle;
    }
}

void Gekko::GameSession::AddLocalInput(i32 player, void* input)
{
    u8* inp = (u8*)input;

    for (u32 i = 0; i < _msg.locals.size(); i++) {
        if (_msg.locals[i]->handle == player) {
            _sync.AddLocalInput(player, inp);
            break;
        }
    }
}

GekkoGameEvent** Gekko::GameSession::UpdateSession(i32* count)
{
    return UpdateSessionWithInputWait(count, nullptr, nullptr);
}

GekkoGameEvent** Gekko::GameSession::UpdateSessionWithInputWait(i32* count, GekkoInputWait wait, void* context)
{
    // reset session events
    _msg.session_events.Reset();

    // connection Handling
    Poll();
    // Poll has already sent the newly submitted official inputs. Keep any
    // connection events from subsequent polls in this same update.
    while (wait && MissingRemoteInput() && wait(context)) {
        Poll();
    }

    HandleDropouts();

    // clear GameEvents
    _game_events.Clear();

    // gameplay
    if (AllActorsValid()) {
        // reset the game event buffer before doing anything else
        _game_events.Reset();

        // add inputs so we can continue the session.
        AddDisconnectedPlayerInputs();

        // rewind any runahead frames from the previous tick
        RewindRunahead();

        // check if we need to rollback
        HandleRollback();

        // check if we need to save the confirmed frame
        HandleSavingConfirmedFrame();

        // send a healthcheck if applicable
        SendSessionHealthCheck();

        // check if the session is still doing alright.
        SessionIntegrityCheck();

        // then advance the session, unless it has reached its advance limit
        const bool at_limit = _advance_limit != GameInput::NULL_FRAME &&
            _sync.GetCurrentFrame() >= _advance_limit;
        if (!at_limit && _game_events.AddAdvanceEvent(_sync, false)) {
            // Frame 0 is the rollback baseline. It is executed only after every
            // peer's real frame-0 input is present, then saved for rollbacks
            // beginning at frame 1.
            const Frame frame = _sync.GetCurrentFrame();
            if (frame == 0 ||
                !_config.limited_saving ||
                IsPlayingLocally() &&
                frame % _config.input_prediction_window == 0) {
                // No rollback will load this frame's state when every remote
                // input for the next frame has already arrived (common when
                // local delay covers the network latency), when there are no
                // remote players, or when the session never rolls back.
                const bool state_optional = !_config.limited_saving && frame > 0 &&
                    (IsLockstepActive() || frame < MinRemoteReceivedFrame());
                _game_events.AddSaveEvent(_sync, _storage, &_last_saved_frame, state_optional);
            }
            _sync.IncrementFrame();
        }

        // run ahead if configured
        if (!at_limit) {
            HandleRunahead();
        }
    }

    *count = _game_events.Count();
    return _game_events.Data();
}

GekkoSessionEvent** Gekko::GameSession::Events(i32* count)
{
    *count = (i32)_msg.session_events.GetRecentEvents().size();
    return _msg.session_events.GetRecentEvents().data();
}

f32 Gekko::GameSession::FramesAhead()
{
    if (!_started) {
        return 0.f;
    }

    f32 sum = 0.f;
    i32 count = 0;
    for (auto& remote : _msg.remotes) {
        if (remote->GetStatus() == Connected) {
            sum += remote->adv_history.GetAverageAdvantage();
            count++;
        }
    }
    return count > 0 ? sum / (f32)count : 0.f;
}

void Gekko::GameSession::NetworkStats(i32 player, GekkoNetworkStats* stats)
{
    std::vector<std::unique_ptr<Player>>* current = &_msg.remotes;

    for (u32 i = 0; i < 2; i++)
    {
        if (i == 1) {
            current = &_msg.spectators;
        }

        for (auto& actor : *current) {
            if (actor->handle == player) {
                actor->stats.UpdateBandwidth();
                stats->kb_sent = actor->stats.kb_sent_per_sec;
                stats->kb_received = actor->stats.kb_received_per_sec;
                stats->last_ping = actor->stats.LastRTT();
                stats->jitter = actor->stats.CalculateJitter();
                stats->avg_ping = actor->stats.CalculateAvgRTT();
                return;
            }
        }
    }
}

void Gekko::GameSession::NetworkPoll()
{
    Poll();
}

bool Gekko::GameSession::MissingRemoteInput()
{
    const Frame frame = _sync.GetCurrentFrame();
    if (!_started || !_host || frame <= 0 || IsLockstepActive() ||
        (_advance_limit != GameInput::NULL_FRAME && frame >= _advance_limit) ||
        _sync.GetMinIncorrectFrame() != GameInput::NULL_FRAME) {
        return false;
    }
    for (const auto& peer : _msg.remotes) {
        if (peer->GetStatus() == Connected && _sync.GetLastReceivedFrom(peer->handle) < frame)
            return true;
    }
    return false;
}

Frame Gekko::GameSession::MinRemoteReceivedFrame()
{
    Frame min = INT_MAX;
    for (const auto& peer : _msg.remotes) {
        min = std::min(min, _sync.GetLastReceivedFrom(peer->handle));
    }
    return min;
}

void Gekko::GameSession::HandleSavingConfirmedFrame()
{
	if (IsLockstepActive() || !_config.limited_saving ||
        IsPlayingLocally()) {
		return;
	}

	const Frame confirmed_frame = _sync.GetMinReceivedFrame();
	const Frame current = _sync.GetCurrentFrame();
	const Frame diff = current - (_last_saved_frame + 1);

	if (diff <= _config.input_prediction_window) {
		return;
	}

	assert(_last_saved_frame < confirmed_frame);

	const Frame sync_frame = _last_saved_frame;
	const Frame frame_to_save = std::min(current - 1, confirmed_frame);

	_sync.SetCurrentFrame(sync_frame);
	_game_events.AddLoadEvent(_sync, _storage);
	_sync.IncrementFrame();

	for (Frame frame = sync_frame + 1; frame < current; frame++) {
        _game_events.AddAdvanceEvent(_sync, true);
		if (frame == frame_to_save) {
            _game_events.AddSaveEvent(_sync, _storage, &_last_saved_frame);
		}
		_sync.IncrementFrame();
	}

	// make sure that we are back where we started.
	assert(_sync.GetCurrentFrame() == current);
}

void Gekko::GameSession::SendSessionHealthCheck()
{
    if (!_config.desync_detection) {
        return;
    }

    // use the largest window seen: after the window shrinks, frames inside the
    // old window may still be predicted and the storage only reaches that far.
    const Frame current = _sync.GetCurrentFrame();
    const Frame confirmed = (current - _max_prediction_window) - 1;

    if (confirmed <= GameInput::NULL_FRAME) {
        return;
    }

    if (confirmed <= _last_sent_healthcheck) {
        return;
    }

    auto sav = _storage.GetState(confirmed);

    assert(sav->frame == confirmed);

    _last_sent_healthcheck = confirmed;

    _msg.local_health[confirmed] = sav->checksum;

    _msg.SendSessionHealth(confirmed, sav->checksum);

    for (auto iter = _msg.local_health.begin();
        iter != _msg.local_health.end(); ) {
        if (iter->first < (confirmed - 100)) {
            iter = _msg.local_health.erase(iter);
        } else {
            ++iter;
        }
    }
}

void Gekko::GameSession::SendNetworkHealthCheck()
{
    _msg.SendNetworkHealth();
}

void Gekko::GameSession::SessionIntegrityCheck()
{
    if (!_config.desync_detection) {
        return;
    }

    for (auto iter = _msg.local_health.begin();
        iter != _msg.local_health.end(); ) {

        for (auto& player : _msg.remotes) {
            if (player->session_health.count(iter->first)) {
                if (player->session_health[iter->first] != iter->second) {
                    _msg.session_events.AddDesyncDetectedEvent(
                        iter->first,
                        player->handle,
                        iter->second,
                        player->session_health[iter->first]
                    );
                }
                player->session_health.erase(iter->first);
            }
        }

        ++iter;
    }
}

void Gekko::GameSession::AddDisconnectedPlayerInputs()
{
	for (auto& player : _msg.remotes) {
		// Blank inputs start once everybody left knows the same last input. Until
		// then the player is predicted like any other.
		const auto dropout = _msg.dropouts.find(player->handle);
		if (dropout != _msg.dropouts.end() && dropout->second.agreed) {
            const Frame last_recv = _sync.GetLastReceivedFrom(player->handle) + 1;
            const Frame current = _sync.GetCurrentFrame();
            // up to and including the current frame: one dropped before frame 0
            // has sent nothing, and frame 0 is never predicted.
            for (Frame i = last_recv; i <= current; i++) {
                _sync.AddRemoteInput(player->handle, _disconnected_input.get(), i);
            }
		}
	}
}

// When a player drops out, their last packets may have reached some of the others
// only, and everybody notices at another moment. If each one filled in blank
// inputs after the last input it has itself, the games would part. So everybody
// sends the others a list of the players who dropped out for them, with the last
// inputs of each, and takes over what it lacks. Lists only grow, and nothing more
// is taken from a player who is on the own list. So once all players who are left
// have sent the same list, nobody can add an input any more, also when somebody
// else drops out meanwhile.
void Gekko::GameSession::HandleDropouts()
{
	bool any = false;
	for (auto& player : _msg.remotes) {
		any = any || player->GetStatus() == Disconnected || player->report_wanted || !player->reported.empty();
	}
	if (!any) {
		return;
	}

	AcceptDropoutReports();

	// from here on nothing they send counts any more.
	for (auto& player : _msg.remotes) {
		if (player->GetStatus() == Disconnected && !_msg.dropouts.count(player->handle)) {
			_msg.DropPlayer(player.get());
			_msg.AddDropout(player->handle, _sync.GetLastReceivedFrom(player->handle));
		}
	}

	// take over the inputs that only others have.
	for (auto& sender : _msg.remotes) {
		for (const auto& [handle, report] : sender->reported) {
			if (sender->GetStatus() == Connected && _msg.dropouts.count(handle)) {
				AdoptDropoutInputs(sender.get(), handle, report);
			}
		}
	}

	bool agreed = true;
	for (auto& player : _msg.remotes) {
		if (player->GetStatus() == Disconnected) {
			agreed = agreed && _msg.dropouts.count(player->handle);
		}
		else if (_msg.GetFirstAtAddress(player.get()) == player.get()) {
			agreed = agreed && _msg.ReportsMatch(player.get());
		}
	}
	if (agreed) {
		for (auto& [handle, dropout] : _msg.dropouts) {
			dropout.agreed = true;
		}
	}

	if (_host) {
		_msg.SendDropoutReports(_host);
	}
}

// Drop the players that others have reported as gone, so that everybody ends up
// with the same list.
void Gekko::GameSession::AcceptDropoutReports()
{
	const u64 now = _msg.TimeSinceEpoch();
	std::vector<Player*> doubted;

	// Somebody whom a player we still play with has dropped is out for us too, whomever
	// else they report.
	for (auto& sender : _msg.remotes) {
		for (const auto& [handle, report] : sender->reported) {
			Player* player = _msg.GetPlayerByHandle(handle);
			if (report.dropped_sender && sender->GetStatus() == Connected &&
				player->GetType() != GekkoLocalPlayer && player->GetStatus() == Connected) {
				_msg.DropPlayer(sender.get());
			}
		}
	}

	for (auto& sender : _msg.remotes) {
		for (const auto& [handle, report] : sender->reported) {
			if (sender->GetStatus() != Connected) {
				break;
			}

			Player* player = _msg.GetPlayerByHandle(handle);
			if (player->GetType() == GekkoLocalPlayer) {
				// it has dropped us and sends nothing more.
				sender->dropped_us = true;
				_msg.DropPlayer(sender.get());
				break;
			}
			if (player->GetStatus() == Disconnected) {
				continue;
			}

			// When only the line between two players breaks, each of them reports
			// the other. Everybody else then keeps the one with the lower handle.
			player = _msg.GetFirstAtAddress(player);
			if (sender->handle < player->handle) {
				_msg.DropPlayer(player);
				continue;
			}
			if (player->reported.count(sender->handle)) {
				continue;
			}

			// The sender has the higher handle: it only counts if the player
			// doesn't answer us, or doesn't report the sender within a while.
			if (player->doubted_since == 0) {
				player->doubted_since = now;
			}
			const u64 heard = std::max(player->doubted_since, player->stats.last_received_message);
			const u64 answer = (u64)player->stats.CalculateAvgRTT() + NetStats::DROPOUT_DOUBT_SILENCE;
			if (now >= heard + answer ||
				now >= player->doubted_since + NetStats::DROPOUT_DOUBT_LIMIT) {
				_msg.DropPlayer(player);
				continue;
			}
			doubted.push_back(player);
		}
	}

	for (auto& player : _msg.remotes) {
		if (std::find(doubted.begin(), doubted.end(), player.get()) == doubted.end()) {
			player->doubted_since = 0;
		}
	}
}

void Gekko::GameSession::AdoptDropoutInputs(Player* sender, Handle handle, const Dropout& report)
{
	const Dropout& own = _msg.dropouts[handle];
	if (own.agreed || report.last_frame <= own.last_frame) {
		return;
	}

	// Nobody can be this far ahead, as in HandleReceivedInputs.
	if (report.last_frame - own.last_frame > 128) {
		_msg.DropPlayer(sender);
		return;
	}

	const Frame first = report.last_frame - (Frame)(report.inputs.size() / _config.input_size) + 1;
	if (first > own.last_frame + 1) {
		printf("dropped player %d: inputs of frames %d to %d are lost\n", handle, own.last_frame + 1, first - 1);
	}

	std::vector<u8> input(_config.input_size);
	for (Frame frame = own.last_frame + 1; frame <= report.last_frame; frame++) {
		if (frame >= first) {
			std::memcpy(input.data(), &report.inputs[(size_t)(frame - first) * _config.input_size], _config.input_size);
		}
		_sync.AddRemoteInput(handle, input.data(), frame);
		_msg.AddDropoutInput(handle, input.data());
	}
}

void Gekko::GameSession::SetAdvanceLimit(i32 frame)
{
    _advance_limit = frame < 0 ? GameInput::NULL_FRAME : frame;
}

i32 Gekko::GameSession::CurrentFrame()
{
    return _sync.GetCurrentFrame();
}

i32 Gekko::GameSession::ConfirmedFrame()
{
    return _sync.GetMinReceivedFrame();
}

bool Gekko::GameSession::PeerStats(i32 handle, GekkoPeerStats* stats)
{
    for (auto& remote : _msg.remotes) {
        if (remote->handle != handle) {
            continue;
        }
        stats->last_received_frame = _sync.GetLastReceivedFrom(handle);
        stats->connected = remote->GetStatus() == Connected;
        stats->frames_ahead = _started ? remote->adv_history.GetAverageAdvantage() : 0.f;
        // last_received_message is on the steady clock in milliseconds.
        const u64 heard = remote->stats.last_received_message;
        const u64 now = (u64)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        stats->silent_ms = heard == 0 || now < heard ? 0u : (u32)std::min<u64>(now - heard, 0xffffffffu);
        return true;
    }
    return false;
}

i32 Gekko::GameSession::PendingRollback()
{
    // The same frames HandleRollback would re-simulate right now.
    if (!_started || IsLockstepActive() || IsPlayingLocally()) {
        return 0;
    }
    const Frame min = _sync.GetMinIncorrectFrame();
    if (min == GameInput::NULL_FRAME || min <= 0) {
        return 0;
    }
    const Frame sync_frame = _config.limited_saving ? _last_saved_frame : min - 1;
    return std::max<i32>(0, _sync.GetCurrentFrame() - 1 - sync_frame);
}

void Gekko::GameSession::DisconnectPlayer(i32 handle)
{
	// Mirror MessageSystem::HandleTooFarBehindActors for a single actor, but
	// without waiting out DISCONNECT_TIMEOUT — the caller already knows the peer
	// is gone (e.g. the lobby server reported it). Once marked Disconnected,
	// HandleDropouts agrees with the other players on their last input. Then
	// AddDisconnectedPlayerInputs feeds idle input for them and the session
	// advances instead of stalling on their missing frames.
	// An actor still Initiating counts too: a session that hasn't started
	// would otherwise wait for it forever.
	for (auto& actor : _msg.remotes) {
		if (actor->handle == handle &&
			(actor->GetStatus() == Connected || actor->GetStatus() == Initiating)) {
			_msg.DropPlayer(actor.get());
			return;
		}
	}
}

void Gekko::GameSession::SetDisconnectTimeout(u32 timeout_ms)
{
    _msg.SetPlayerDisconnectTimeout(timeout_ms);
}

void Gekko::GameSession::SetDisconnectedInput(const void* input)
{
    if (_disconnected_input && input) {
        std::memcpy(_disconnected_input.get(), input, _config.input_size);
    }
}

void Gekko::GameSession::SendSpectatorInputs()
{
	const Frame current = _msg.GetLastAddedInput(true) + 1;
	const Frame confirmed = _sync.GetMinReceivedFrame();

	std::unique_ptr<u8[]> inputs;
	for (Frame frame = current; frame <= confirmed; frame++) {
		if (!_sync.GetSpectatorInputs(inputs, frame)) {
			break;
		}
		_msg.AddSpectatorInput(frame, inputs.get());
	}
}

void Gekko::GameSession::HandleRollback()
{
	if (IsLockstepActive() || IsPlayingLocally()) {
        return;
    }

	const Frame current = _sync.GetCurrentFrame();
	const Frame min = _sync.GetMinIncorrectFrame();

    // Frame 0 is never predicted, so the first valid rollback restores its
    // post-frame state and re-simulates beginning at frame 1.
    if (min == GameInput::NULL_FRAME) {
        return;
    }
	assert(min > 0);
	if (min <= 0) {
		return;
	}

	const Frame sync_frame = _config.limited_saving ? _last_saved_frame : min - 1;
	const Frame frame_to_save = std::min(current - 1, min);
    const Frame confirmed = MinRemoteReceivedFrame();

	// load the sync frame
 	_sync.SetCurrentFrame(sync_frame);
	_game_events.AddLoadEvent(_sync, _storage);
	_sync.IncrementFrame();

	for (Frame frame = sync_frame + 1; frame < current; frame++) {
        _game_events.AddAdvanceEvent(_sync, true);
		if (!_config.limited_saving || frame == frame_to_save) {
            // A new mismatch can only occur after confirmed and loads its predecessor.
            const bool state_optional = !_config.limited_saving && frame < confirmed;
            _game_events.AddSaveEvent(_sync, _storage, &_last_saved_frame, state_optional);
		}
		_sync.IncrementFrame();
	}

    // clear the marked mispredictions up to this point in the input buffer
    _sync.ClearIncorrectFramesUpTo(current);

	// make sure that we are back where we started.
	assert(_sync.GetCurrentFrame() == current);
}

void Gekko::GameSession::Poll()
{
	// return if no host is defined.
    if (!_host) {
        return;
    }

    // fetch data from network
    int length = 0;
	auto data = _host->receive_data(&length);

    // process the data we received
    _msg.HandleData(_host, data, length);

	// handle received inputs
	HandleReceivedInputs();

	// add local input for the network
	SendLocalInputs();

	// send inputs to spectators
	SendSpectatorInputs();

    // send network health update
    SendNetworkHealthCheck();

	// now send data
	_msg.SendPendingOutput(_host);
}

bool Gekko::GameSession::AllActorsValid()
{
	if (!_started) {
		if (!_msg.CheckStatusActors()) {
			return false;
		}

		// if none returned that the session is ready!
        _msg.session_events.AddSessionStartedEvent();

        _started = true;

		return true;
	}

	return true;
}

void Gekko::GameSession::HandleReceivedInputs()
{
    for (auto& remote : _msg.remotes) {
        if (remote->GetStatus() != Connected) continue;

        {
            auto handle = remote->handle;
            const Frame last_recv = _sync.GetLastReceivedFrom(handle) + 1;
            const Frame last_added = _msg.GetLastAddedInputFrom(handle);

            // A peer can send up to 65535 frames in one packet. Release builds
            // compile asserts out, so disconnect it instead (as upstream does)
            // rather than leaving its inputs stuck beyond the window.
            if (last_added - last_recv > 128) {
                DisconnectPlayer(handle);
                continue;
            }

            auto& input_q = _msg.GetNetPlayerQueue(handle);
            const Frame min_frame = last_added - (i32)input_q.size() + 1;
            const Frame current_frame = _sync.GetCurrentFrame();
            const Frame local_delay = (Frame)GetMinLocalDelay();
            for (int i = last_recv; i <= last_added; i++) {
                if (i >= min_frame) {
                    int current_idx = i - min_frame;
                    u8* input = input_q[current_idx].get();
                    _sync.AddRemoteInput(handle, input, i);
                    const i8 local_adv =
                        (i8)DelayBalancedAdvantage(current_frame, i, local_delay);
                    _msg.SendInputAck(handle, i, local_adv);
                }
            }
        }
    }
}

void Gekko::GameSession::SendLocalInputs()
{
	if (!_msg.locals.empty() && _started) {
		const Frame current = _msg.GetLastAddedInput(false) + 1;
        const Frame delay = GetMinLocalDelay();

		auto input = std::make_unique<u8[]>(_config.input_size);
		for (Frame frame = current; frame <= current + delay; frame++) {
            for (auto& player : _msg.locals) {
                if (!_sync.GetLocalInput(player->handle, input, frame)) {
                    return;
                }
                _msg.AddInput(frame, player->handle, input.get());
            }
            // Record per-peer advantage snapshot once per actual game frame
            if (frame == current) {
                const Frame current_frame = _sync.GetCurrentFrame();
                for (auto& remote : _msg.remotes) {
                    if (remote->GetStatus() == Connected) {
                        const i8 local_adv = (i8)DelayBalancedAdvantage(
                            current_frame, _sync.GetLastReceivedFrom(remote->handle), (Frame)delay);
                        remote->adv_history.SetLocalAdvantage(local_adv);
                        remote->adv_history.Update(frame);
                    }
                }
            }
		}
	}
}

u8 Gekko::GameSession::GetMinLocalDelay()
{
	u8 min = UINT8_MAX;
	for (auto& player : _msg.locals) {
		min = std::min(_sync.GetLocalDelay(player->handle), min);
	}
	return min;
}

bool Gekko::GameSession::IsPlayingLocally()
{
	return _msg.remotes.empty() && !_msg.locals.empty();
}

bool Gekko::GameSession::IsLockstepActive() const
{
    return _config.input_prediction_window == 0;
}

void Gekko::GameSession::RewindRunahead()
{
    if (_runahead_start_frame == GameInput::NULL_FRAME) {
        return;
    }

    _game_events.AddRunaheadLoadEvent(_storage);
    _runahead_start_frame = GameInput::NULL_FRAME;
}

void Gekko::GameSession::HandleRunahead()
{
    if (IsLockstepActive() || _runahead_frames == 0) {
        return;
    }

    _runahead_start_frame = _sync.GetCurrentFrame();
    _game_events.AddRunaheadSaveEvent(_sync, _storage);

    _sync.SetRunaheadMode(true);
    for (u8 i = 0; i < _runahead_frames; i++) {
        if (!_game_events.AddAdvanceEvent(_sync, false, true)) {
            break;
        }
        _sync.IncrementFrame();
    }
    _sync.SetRunaheadMode(false);

    // Reset back to the real frame so AddLocalInput and network logic see the correct frame
    _sync.SetCurrentFrame(_runahead_start_frame);
}
