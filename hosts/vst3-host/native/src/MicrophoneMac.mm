#import <AVFoundation/AVFoundation.h>

namespace soundor::vst3host
{
    // Poll on the UI thread so the permission dialog can run without
    // retaining a reference to a player that may have been closed.
    int microphonePermission(bool request)
    {
        const auto status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (status == AVAuthorizationStatusAuthorized)
            return 1;
        if (status != AVAuthorizationStatusNotDetermined)
            return -1;
        if (request)
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                                     completionHandler:^(BOOL) {
                                     }];
        return 0;
    }
} // namespace soundor::vst3host
