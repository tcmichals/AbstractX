# AbstractX Driver Interfaces

What a driver offers to the application. The headers in `include/abstractx/hal/` are the full list; the requirements are
`[SPEC-HAL-*]` in [`DESIGN_SPECIFICATION.md`](../DESIGN_SPECIFICATION.md). How a transfer runs inside a target is `[SPEC-TGT-06]` in
[`targets/SPECIFICATION.md`](../../targets/SPECIFICATION.md).

Every transfer is a `co_await`. The coroutine waits, the processor does not. `init()` of a bus is a direct call at start-up.

| Interface | Header | Transfers | Get it with |
| :--- | :--- | :--- | :--- |
| `ISpi` | [`spi.hpp`](../../include/abstractx/hal/spi.hpp) | `transfer_async(tx, rx)`, `write_then_read_async(dev, ...)`, `read_regs_async(dev, reg, out)`, `write_regs_async(...)` | `get_spi_port(n)` |
| `II2c` | [`i2c.hpp`](../../include/abstractx/hal/i2c.hpp) | `transfer_async(address, ...)`, `read_regs_async(...)`, `write_regs_async(...)`, `probe_async(...)`, `recover_bus_async()` | `get_i2c_port(n)` |
| `IUart` | [`uart.hpp`](../../include/abstractx/hal/uart.hpp) | `read_async(min_bytes, timeout_us)`, `write_async(buffer)`, `send_break_async(us)` | `get_uart_port(n)` |
| `ITimer` | [`timer.hpp`](../../include/abstractx/hal/timer.hpp) | `sleep_us_async(us)`, `sleep_ms_async(ms)`; time with `get_time_us()` | `get_timer_driver()` |
| `IGpio` | [`gpio.hpp`](../../include/abstractx/hal/gpio.hpp) | direct calls; an edge calls a handler in interrupt context | `get_gpio_driver()` |
| `AsyncMailboxDriver` | [`mailbox.hpp`](../../include/abstractx/hal/mailbox.hpp) | `notify_async(channel, message)` | no common function |

* A multi-step transaction holds the bus with `lock_async()`.
* The I2C calls `write_read_sync()`, `write_sync()` and `read_sync()` still exist and are deprecated (`[SPEC-HAL-11]`). Do not call them from a coroutine.
* What each target supports is in the table after `[SPEC-HAL-11]`.
* Memory addresses are in each target's specification.
