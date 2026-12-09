#include "MicrophoneAccess.h"

#import <AVFoundation/AVFoundation.h>

#include <memory>
#include <utility>

namespace reckless::audio
{
namespace
{
/** AVFoundation's answer for audio in the toolkit's words.
    @param status  AVFoundation's answer
    @return        the same answer */
MicrophoneAccess FromStatus(AVAuthorizationStatus status)
{
    switch (status)
    {
    case AVAuthorizationStatusAuthorized:
        return MicrophoneAccess::kGranted;
    case AVAuthorizationStatusDenied:
        return MicrophoneAccess::kRefused;
    case AVAuthorizationStatusRestricted:
        return MicrophoneAccess::kRestricted;
    case AVAuthorizationStatusNotDetermined:
        return MicrophoneAccess::kUndecided;
    }
    return MicrophoneAccess::kUndecided;
}
} // namespace

MicrophoneAccess SystemMicrophoneAccess()
{
    return FromStatus([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]);
}

void AskSystemForMicrophoneAccess(std::function<void(MicrophoneAccess)> answered)
{
    // The question is the system's own window. The answer comes on a queue of AVFoundation's and is read afresh there,
    // so a restriction is told as one rather than as a plain refusal.
    auto shared = std::make_shared<std::function<void(MicrophoneAccess)>>(std::move(answered));
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                             completionHandler:^(BOOL) {
                               (*shared)(SystemMicrophoneAccess());
                             }];
}
} // namespace reckless::audio
