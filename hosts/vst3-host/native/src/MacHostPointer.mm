#include "MacHostPointer.h"

#import <Cocoa/Cocoa.h>
#include <imgui.h>

namespace soundor::vst3host
{
    MacHostPointer::MacHostPointer(void* editor, ImGuiIO& io, std::function<void()> invalidate)
    {
        NSView* view = static_cast<NSView*>(editor);
        NSView* content = [view superview];
        const auto mask = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged
                          | NSEventMaskMouseMoved | NSEventMaskScrollWheel;
        // Cocoa can dispatch motion to the plug-in's NSView while the SDL
        // backend still has a previous position. Use each actual click's
        // location, in content points (not Retina backing pixels).
        monitor_ = [NSEvent
            addLocalMonitorForEventsMatchingMask:mask
                                         handler:^NSEvent*(NSEvent* event) {
                                           if ([event window] == nil || [event window] != [content window])
                                               return event;
                                           const NSPoint point = [content convertPoint:[event locationInWindow]
                                                                              fromView:nil];
                                           const NSRect bounds = [content bounds];
                                           const bool host =
                                               NSPointInRect(point, bounds) && ! NSPointInRect(point, [view frame]);
                                           const auto type = [event type];
                                           if (type == NSEventTypeLeftMouseDown)
                                               dragging_ = host;
                                           const bool release = type == NSEventTypeLeftMouseUp;
                                           if ((release || type == NSEventTypeLeftMouseDragged) ? ! dragging_ : ! host)
                                               return event;

                                           const CGFloat y = [content isFlipped] ? point.y - NSMinY(bounds)
                                                                                 : NSMaxY(bounds) - point.y;
                                           io.AddMousePosEvent(static_cast<float>(point.x - NSMinX(bounds)),
                                                               static_cast<float>(y));
                                           if (type == NSEventTypeLeftMouseDown || release)
                                           {
                                               io.AddMouseButtonEvent(ImGuiMouseButton_Left, ! release);
                                               if (release)
                                                   dragging_ = false;
                                           }
                                           else if (type == NSEventTypeScrollWheel)
                                           {
                                               const float unit = [event hasPreciseScrollingDeltas] ? 0.1F : 1.0F;
                                               io.AddMouseWheelEvent(static_cast<float>([event scrollingDeltaX]) * unit,
                                                                     static_cast<float>([event scrollingDeltaY])
                                                                         * unit);
                                           }
                                           invalidate();
                                           return event;
                                         }];
    }

    MacHostPointer::~MacHostPointer()
    {
        if (monitor_ != nullptr)
            [NSEvent removeMonitor:static_cast<id>(monitor_)];
    }
} // namespace soundor::vst3host
