# STM32 Laser Timing Simulator

The synchronisation electronics of a femtosecond laser, built from **four chained hardware timers** on an
STM32 NUCLEO-F767ZI (Zephyr RTOS), controlled over Ethernet and characterised with a logic analyser.

A mode-locked oscillator emits a continuous pulse train; the laser's electronics divide it down, pick
pulses for amplification, delay the Pockels-cell trigger to land between oscillator pulses, and generate
bursts. This project reproduces that chain, scaled from ~76 MHz to 1 MHz so a 24 MS/s logic analyser
can see it, and measures why it must be done in hardware rather than software.

![Burst mode](docs/burst_div5.png)

## Timer chain (zero CPU involvement after setup)

```
TIM3 oscillator 1 MHz ──TRGO──► TIM2 divider ÷N ──TRGO──┬──► TIM4 delayed trigger   PD15 / D9
     PA6 / D12                                           └──► TIM1 k-pulse burst     PE9  / D6
```

| Timer | Laser equivalent | Implementation |
|---|---|---|
| TIM3 | mode-locked oscillator | PWM, 1 µs period, 200 ns pulses |
| TIM2 | pulse divider (amplifier repetition rate) | external-clock slave counting TIM3 TRGO, TRGO every N |
| TIM4 | delay generator for the Pockels cell | one-pulse mode, triggered by TIM2, 9.26 ns steps |
| TIM1 | burst / pulse picker | one-pulse mode + repetition counter, combined-PWM window, 4.63 ns steps |

All settings use preload (shadow) registers, so changes take effect at the end of the current cycle:
no runt or doubled pulses while reconfiguring.

## Control (UDP port 5006)

| Command | Effect |
|---|---|
| `div <2-1000000>` | divider N, trigger rate = 1 MHz / N |
| `delay <0-800>` | delay after the oscillator pulse (ns) |
| `width <20-500>` | trigger/burst pulse width (ns) |
| `burst <1-100>` | pulses per burst |
| `stop` / `start` | gate triggers (shutter); oscillator keeps running |
| `status` | current settings |

```
z4> div 5
OK div=5 (200000 Hz) delay=300 ns width=200 ns burst=3 RUNNING
z4> burst 4
OK div=5 (200000 Hz) delay=300 ns width=200 ns burst=4 RUNNING
```

## Results

**Divider and delay.** Trigger every N oscillator pulses; pulse width measured 208.8 ns (set 204 ns,
within one 41.7 ns analyser sample).

![Divider and delayed trigger](docs/divider_delay.png)

**Hardware vs software timing.** A fourth output is generated the naive way: the TIM2 overflow interrupt
toggles a GPIO (PF13 / D7). 33 331 triggers were recorded at 24 MS/s while the board was flooded with
network traffic (`ping -f`), and each trigger's delay after the preceding oscillator edge was measured
(`jitter.py`):

| | Hardware trigger (TIM4) | Software trigger (ISR) |
|---|---|---|
| mean delay | 312.5 ns | 215.2 ns |
| min ... max | 292 ... 333 ns | 167 ... **875 ns** |
| spread | **41.7 ns (1 sample)** | **708 ns** |

![Delay histogram](docs/jitter.png)

- **Hardware trigger: no measurable jitter.** Every delay is 7 or 8 analyser samples, 50/50, i.e. the
  "jitter" is purely the analyser's quantisation (sd = 41.67/2 = 20.8 ns exactly). Because the analyser
  clock is asynchronous, the mean (312.5 ns) resolves the true delay below one sample: 296 ns programmed
  + ~16 ns (≈ 2 timer clocks) of internal trigger-synchronisation latency.
- **Software trigger: fast on average, unbounded worst case.** Typical ISR latency ≈ 215 ns (~46 CPU
  cycles), but competing interrupts delayed some triggers by up to 660 ns more, two thirds of an
  oscillator period. Its sd (16 ns) hides this; the worst case shows it.

**Conclusion:** for laser timing the relevant figure is the worst case, not the average. Hardware timer
chains (or FPGAs) give a worst case equal to the typical case; interrupt-driven software does not.

![All outputs](docs/hw_vs_sw.png)

## Wiring (logic analyser)

| Analyser | NUCLEO | Signal |
|---|---|---|
| CH1 (D0) | D12 / PA6 | oscillator |
| CH2 (D1) | D9 / PD15 | hardware trigger |
| CH3 (D2) | D6 / PE9 | burst |
| CH4 (D3) | D7 / PF13 | software trigger |
| GND | GND | |

## Build and run

```bash
west build -p always -b nucleo_f767zi path/to/laser-timing-simulator
west flash
python3 cmd.py                       # board at 192.168.50.2, laptop 192.168.50.1
sigrok-cli -d fx2lafw --config samplerate=24m --samples 8m -O binary -o cap.bin
python3 jitter.py cap.bin
```

## Possible extensions

- On-chip input capture (216 MHz timer) to measure delay and jitter to ~5 ns per edge
- Coarse delay in whole oscillator periods plus fine delay, for delays longer than one period
- Locking the oscillator to an external reference clock (as for synchronisation to accelerators)
