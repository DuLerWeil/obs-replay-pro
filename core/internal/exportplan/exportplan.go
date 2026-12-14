// Package exportplan turns the packets of one replay snapshot into the ordered
// list the mux helper is fed.
//
// The replay cache stores packets in arrival order, one stream per track, and
// every snapshot starts wherever the encoder happened to be: the first video
// packet can carry an arbitrary presentation timestamp and each audio track has
// its own clock. Before the packets can be concatenated they have to be
//
//   - rebased so the export starts at zero (per-track first packet becomes the
//     origin of that track),
//   - offset by the length of the ranges merged before it (the multi-selection
//     export writes several ranges one after another), and
//   - interleaved by dts so video and audio reach the muxer in order.
//
// Only timestamps are computed here. The packets themselves (payload and the
// libobs references that keep them alive) stay on the C side; the caller refs
// the source packet and writes the three prepared timestamps into its copy.
package exportplan

// Packet is the timestamp side of one encoder packet, mirroring the fields of
// struct encoder_packet the plan needs.
type Packet struct {
	// Type is the obs_encoder_type value: 0 video, 1 audio.
	Type int32
	// TrackIdx is the audio track, unused for video.
	TrackIdx uint32
	DtsUsec  int64
	Dts      int64
	Pts      int64
	// TimebaseDen scales Pts/Dts into microseconds for the merge offset.
	TimebaseDen int64
}

// Prepared is one entry of the mux list: which source packet to write, and the
// timestamps its copy must carry.
type Prepared struct {
	SourceIndex int32
	DtsUsec     int64
	Dts         int64
	Pts         int64
}

const (
	// TypeVideo is OBS_ENCODER_VIDEO.
	TypeVideo int32 = 0
	// TypeAudio is OBS_ENCODER_AUDIO.
	TypeAudio int32 = 1
)

// maxAudioTracks bounds the per-track origin arrays. libobs stops at
// MAX_AUDIO_MIXES (6); anything above this is treated as an untracked audio
// packet instead of indexing out of range.
const maxAudioTracks = 64

// Plan orders one snapshot for baseOffsetUsec, the total duration of the ranges
// merged before this one (0 for a plain save or the first range).
//
// The returned slice has one entry per input packet, sorted by dts_usec. Ties
// keep the packet that was prepared later in front, which is what the reference
// implementation's backward insertion scan does.
func Plan(packets []Packet, baseOffsetUsec int64) []Prepared {
	if len(packets) == 0 {
		return nil
	}

	var (
		foundVideo     bool
		videoOffset    int64
		videoPtsOffset int64
		audioOffsets   [maxAudioTracks]int64
		audioDts       [maxAudioTracks]int64
		foundAudio     [maxAudioTracks]bool
	)

	prepared := make([]Prepared, 0, len(packets))

	for i := range packets {
		packet := &packets[i]
		track := int(packet.TrackIdx)
		tracked := packet.Type == TypeAudio && track >= 0 && track < maxAudioTracks

		if packet.Type == TypeVideo {
			if !foundVideo {
				videoPtsOffset = packet.Pts
				if packet.TimebaseDen > 0 {
					videoOffset = videoPtsOffset * 1000000 / packet.TimebaseDen
				}
				foundVideo = true
			}
		} else if tracked && !foundAudio[track] {
			foundAudio[track] = true
			audioOffsets[track] = packet.DtsUsec
			audioDts[track] = packet.Dts
		}

		dtsUsec := packet.DtsUsec
		dts := packet.Dts
		pts := packet.Pts

		if packet.Type == TypeVideo {
			dtsUsec -= videoOffset
			dts -= videoPtsOffset
			pts -= videoPtsOffset
		} else if tracked {
			dtsUsec -= audioOffsets[track]
			dts -= audioDts[track]
			pts -= audioDts[track]
		}

		var rawBase int64
		if packet.TimebaseDen > 0 {
			rawBase = baseOffsetUsec * packet.TimebaseDen / 1000000
		}

		dtsUsec += baseOffsetUsec
		dts += rawBase
		pts += rawBase

		// Insert before every entry that does not sort strictly earlier, so a
		// packet with an equal timestamp ends up in front of the ones already
		// prepared.
		position := len(prepared)
		for position > 0 && prepared[position-1].DtsUsec >= dtsUsec {
			position--
		}

		prepared = append(prepared, Prepared{})
		copy(prepared[position+1:], prepared[position:])
		prepared[position] = Prepared{
			SourceIndex: int32(i),
			DtsUsec:     dtsUsec,
			Dts:         dts,
			Pts:         pts,
		}
	}

	return prepared
}
