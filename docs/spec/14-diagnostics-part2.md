# 14. Diagnostics, part 2

**Status**: Accepted
**API version**: 1.3.1

This part specifies programmatic capture. The validation tracker with its access declarations, the
counters and the scope timings are in [part 1](14-diagnostics.md).

## Programmatic capture

### `Device::beginCapture`
```cpp
Result<void> Device::beginCapture(std::string_view path) noexcept;
```
Starts a GPU capture of everything the device's queues execute until `Device::endCapture`, written
to `path`. The caller supplies the platform's extension: `.gputrace` on Metal 4, `.wpix` on the
D3D12 backend. The call returns an error when capture tooling is unavailable: on Metal 4 when
capture is not enabled, or when the process-global `MTL::CaptureManager` is capturing for another
device or tool; on the D3D12 backend when the device was created without `DeviceDesc::enableCapture`
([device](02-device.md)), which loads the PIX GPU capturer before the native device exists, or with
it and no capturer loaded. It also returns an error when the destination cannot be written. After an
error no capture is in progress. `Capabilities::capture` ([device](02-device.md)) reports whether
the call can succeed at all. RenderDoc is the Vulkan counterpart and is reserved.

#### Valid usage
- `VU-rojo-diag-0008` No capture started by this device's `Device::beginCapture` is in progress.
- `VU-rojo-diag-0009` `path` is not empty.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::CaptureManager::startCapture` with an `MTL::CaptureDescriptor`, capturing the device to a GPU trace document | `BeginProgrammaticGpuCapture`, the export of the loaded `WinPixGpuCapturer.dll` that `PIXBeginCapture` with `PIX_CAPTURE_GPU` calls, given the absolute file name; `Unsupported` naming PIX while the capturer is not loaded | reserved: RenderDoc `StartFrameCapture` with `SetCaptureFilePathTemplate` |
| Cost | native | native | native: RenderDoc in-application API |

### `Device::endCapture`
```cpp
void Device::endCapture() noexcept;
```
Ends the capture `Device::beginCapture` started and finishes writing its file. Work submitted
before the call is in the capture.

#### Valid usage
- `VU-rojo-diag-0010` A capture started by this device's `Device::beginCapture` is in progress.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::CaptureManager::stopCapture` | `EndProgrammaticGpuCapture`, the export of `WinPixGpuCapturer.dll` that `PIXEndCapture` calls | reserved: RenderDoc `EndFrameCapture` |
| Cost | native | native | native: RenderDoc in-application API |
