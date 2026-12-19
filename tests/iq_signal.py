"""Convert the 1250 Hz FT4 reference to narrowband IQ using a quadrature delay."""
import array
import sys
import wave


def ft4_iq(filename, little_endian):
    with wave.open(filename, 'rb') as audio:
        assert audio.getparams()[:3] == (1, 2, 12000)
        samples = array.array('h', audio.readframes(90000))
    if sys.byteorder != 'little':
        samples.byteswap()
    # Two samples ≈ 75 degrees at 1250 Hz. Delaying Q, not I, puts the
    # carrier above the dial. Add a guard for the channel filter's group delay.
    samples.extend([0] * 1024)
    interleaved = array.array('h', [0]) * (2 * len(samples))
    interleaved[::2] = samples
    interleaved[5::2] = samples[:-2]
    if (sys.byteorder == 'little') != little_endian:
        interleaved.byteswap()
    return interleaved.tobytes()
