// The Yaobcast camera as macOS sees it. macOS runs this as its own small sandboxed program.
// It has two streams: Yaobcast writes pictures to the sink, and other programs read them from the
// source.
#import <CoreMediaIO/CoreMediaIO.h>
#import <Foundation/Foundation.h>
#import <IOKit/audio/IOAudioTypes.h>
#import <VideoToolbox/VideoToolbox.h>

#include "platform/camera_mac.hpp"

static constexpr CMVideoDimensions kSizes[] = {{1920, 1080}, {1280, 720},  {3840, 2160},
                                               {2560, 1440}, {1760, 1328}, {960, 540},
                                               {640, 480},   {640, 360}};
static constexpr int kSizeCount = sizeof kSizes / sizeof *kSizes;

// The camera. It moves pictures from the sink to the source.
@interface Camera : NSObject <CMIOExtensionProviderSource, CMIOExtensionDeviceSource>
- (void)start:(BOOL)sink client:(CMIOExtensionClient*)client;
- (void)stop:(BOOL)sink;
- (void)setFormat:(int)index;
- (CMIOExtensionProvider*)provider;
@end

// Tells macOS about one of the two streams.
@interface Stream : NSObject <CMIOExtensionStreamSource>
@property(readonly) CMIOExtensionStream* stream;
@end

// ---------------------------------------------------------------- Stream

@implementation Stream {
    __weak Camera* _camera;
    BOOL _sink;
    int _format;  // index in kSizes
    NSDictionary* _duration;
    CMIOExtensionClient* _client;
    NSArray<CMIOExtensionStreamFormat*>* _formats;
}

- (instancetype)initWithCamera:(Camera*)camera sink:(BOOL)sink {
    if (!(self = [super init])) return nil;
    _camera = camera;
    _sink = sink;
    _duration = CFBridgingRelease(CMTimeCopyAsDictionary(CMTimeMake(1, 30), nullptr));
    NSMutableArray* formats = [NSMutableArray new];
    const id matrix = (id)kCMFormatDescriptionExtension_YCbCrMatrix;
    NSDictionary* colour = @{matrix : (id)kCMFormatDescriptionYCbCrMatrix_ITU_R_601_4};
    for (const auto& size : kSizes) {
        Cf<CMFormatDescriptionRef> description;
        CMVideoFormatDescriptionCreate(nullptr, kPixelFormat, size.width, size.height,
                                       (__bridge CFDictionaryRef)colour, description.out());
        if (!description) return nil;
        [formats
            addObject:[CMIOExtensionStreamFormat streamFormatWithFormatDescription:description.get()
                                                                  maxFrameDuration:CMTimeMake(1, 5)
                                                                  minFrameDuration:CMTimeMake(1, 60)
                                                               validFrameDurations:nil]];
    }
    _formats = formats;
    _stream = [CMIOExtensionStream
        streamWithLocalizedName:sink ? @"Yaobcast input" : @"Yaobcast"
                       streamID:[[NSUUID alloc] initWithUUIDString:sink ? kSinkId : kSourceId]
                      direction:sink ? CMIOExtensionStreamDirectionSink
                                     : CMIOExtensionStreamDirectionSource
                      clockType:CMIOExtensionStreamClockTypeHostTime
                         source:self];
    return self;
}

- (NSArray<CMIOExtensionStreamFormat*>*)formats {
    return _formats;
}

- (NSSet<CMIOExtensionProperty>*)availableProperties {
    NSSet* both = [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex,
                                        CMIOExtensionPropertyStreamFrameDuration, nil];
    return !_sink ? both : [both setByAddingObjectsFromArray:@[
        CMIOExtensionPropertyStreamSinkBufferQueueSize,
        CMIOExtensionPropertyStreamSinkBuffersRequiredForStartup
    ]];
}

- (CMIOExtensionStreamProperties*)streamPropertiesForProperties:
                                      (NSSet<CMIOExtensionProperty>*)properties
                                                          error:(NSError**)error {
    CMIOExtensionStreamProperties* p =
        [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex])
        p.activeFormatIndex = @(_format);
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration])
        p.frameDuration = _duration;
    if ([properties containsObject:CMIOExtensionPropertyStreamSinkBufferQueueSize])
        p.sinkBufferQueueSize = @2;
    if ([properties containsObject:CMIOExtensionPropertyStreamSinkBuffersRequiredForStartup])
        p.sinkBuffersRequiredForStartup = @1;
    return p;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties*)p error:(NSError**)error {
    if (NSNumber* index = p.activeFormatIndex;
        index && index.intValue >= 0 && index.intValue < kSizeCount) {
        _format = index.intValue;
        if (!_sink) [_camera setFormat:_format];
    }
    if (p.frameDuration) _duration = p.frameDuration;
    return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient*)client {
    _client = client;
    return YES;
}

- (BOOL)startStreamAndReturnError:(NSError**)error {
    [_camera start:_sink client:_client];
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError**)error {
    [_camera stop:_sink];
    return YES;
}
@end

// ---------------------------------------------------------------- Camera

@implementation Camera {
    // Everything here is used on this queue only. macOS calls the methods of both classes on it
    // too.
    dispatch_queue_t _queue;
    Stream *_source, *_sink;
    CMIOExtensionProvider* _provider;
    CMIOExtensionDevice* _device;
    dispatch_source_t _idle;  // runs while somebody reads
    int _readers;             // programs that read the source
    int _generation;          // counts starts and stops of the sink, so old answers are ignored
    int _format;              // index in kSizes
    uint64_t _last;           // time of the last picture from Yaobcast
    Cf<CVPixelBufferPoolRef> _pool;
    Cf<VTPixelTransferSessionRef> _scaler;
}

- (instancetype)init {
    if (!(self = [super init])) return nil;
    _queue = dispatch_queue_create("io.github.yusepp.yaobcast.camera",
                                   dispatch_queue_attr_make_with_qos_class(
                                       DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    _provider = [CMIOExtensionProvider providerWithSource:self clientQueue:_queue];
    _device =
        [CMIOExtensionDevice deviceWithLocalizedName:@"Yaobcast"
                                            deviceID:[[NSUUID alloc] initWithUUIDString:kDeviceId]
                                      legacyDeviceID:kDeviceId
                                              source:self];
    _source = [[Stream alloc] initWithCamera:self sink:NO];
    _sink = [[Stream alloc] initWithCamera:self sink:YES];
    VTPixelTransferSessionCreate(nullptr, _scaler.out());
    if (!_source || !_sink || !_scaler) return nil;
    VTSessionSetProperty(_scaler.get(), kVTPixelTransferPropertyKey_ScalingMode,
                         kVTScalingMode_Letterbox);
    [self setFormat:0];
    NSError* error = nil;
    if (![_device addStream:_source.stream error:&error] ||
        ![_device addStream:_sink.stream error:&error] ||
        ![_provider addDevice:_device error:&error]) {
        NSLog(@"Yaobcast camera: %@", error);
        return nil;
    }
    return self;
}

- (CMIOExtensionProvider*)provider {
    return _provider;
}

- (void)setFormat:(int)index {
    if (_pool && index == _format) return;
    _format = index;
    _pool = make_pool(kSizes[index].width, kSizes[index].height);
}

// A buffer of the size that the readers asked for.
- (Cf<CVPixelBufferRef>)emptyBuffer {
    NSDictionary* limit = @{(id)kCVPixelBufferPoolAllocationThresholdKey : @8};
    Cf<CVPixelBufferRef> buffer;
    if (_pool)
        CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(
            nullptr, _pool.get(), (__bridge CFDictionaryRef)limit, buffer.out());
    return buffer;
}

// Sends `picture` at the size the readers asked for. Without a picture, sends a dark one.
- (void)send:(CVPixelBufferRef)picture time:(CMTime)time {
    const auto size = kSizes[_format];
    const bool fits = picture && CVPixelBufferGetPixelFormatType(picture) == kPixelFormat &&
                      int(CVPixelBufferGetWidth(picture)) == size.width &&
                      int(CVPixelBufferGetHeight(picture)) == size.height;
    Cf<CVPixelBufferRef> buffer = fits ? Cf<CVPixelBufferRef>::share(picture) : [self emptyBuffer];
    if (!buffer) return;
    if (picture && !fits) VTPixelTransferSessionTransferImage(_scaler.get(), picture, buffer.get());
    if (!picture) {
        if (const PixelLock lock(buffer.get()); lock) {
            memset(lock.plane(0), 32, lock.step(0) * size_t(size.height));
            memset(lock.plane(1), 128, lock.step(1) * size_t(size.height / 2));
        }
    }
    if (!fits) mark_bt601(buffer.get());

    if (const auto sample = make_sample(buffer.get(), time))
        [_source.stream sendSampleBuffer:sample.get()
                           discontinuity:CMIOExtensionStreamDiscontinuityFlagNone
                   hostTimeInNanoseconds:uint64_t(CMTimeGetSeconds(time) * NSEC_PER_SEC)];
}

// Takes pictures from Yaobcast, one after the other, until the sink stops.
- (void)consume:(CMIOExtensionClient*)client generation:(int)generation {
    if (generation != _generation) return;
    [_sink.stream
        consumeSampleBufferFromClient:client
                    completionHandler:^(CMSampleBufferRef answer, uint64_t number,
                                        CMIOExtensionStreamDiscontinuityFlags, BOOL, NSError*) {
                      const auto sample = Cf<CMSampleBufferRef>::share(answer);
                      // Without a picture, look again soon. The answer does not wait for the
                      // next picture.
                      const int64_t wait = answer ? 0 : 4 * NSEC_PER_MSEC;
                      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, wait), self->_queue, ^{
                        if (sample) [self forward:sample.get() number:number];
                        [self consume:client generation:generation];
                      });
                    }];
}

- (void)forward:(CMSampleBufferRef)sample number:(uint64_t)number {
    const CMTime now = CMClockGetTime(CMClockGetHostTimeClock());
    _last = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const CVPixelBufferRef picture = CMSampleBufferGetImageBuffer(sample);
    if (picture && _readers > 0) [self send:picture time:now];
    [_sink.stream notifyScheduledOutputChanged:[CMIOExtensionScheduledOutput
                                                   scheduledOutputWithSequenceNumber:number
                                                               hostTimeInNanoseconds:_last]];
}

- (void)start:(BOOL)sink client:(CMIOExtensionClient*)client {
    if (sink) return [self consume:client generation:++_generation];
    if (_readers++ > 0) return;
    // Programs expect pictures at all times, so send dark ones while Yaobcast sends none.
    _idle = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
    dispatch_source_set_timer(_idle, DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC, 10 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(_idle, ^{
      if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - self->_last > 500 * NSEC_PER_MSEC)
          [self send:nullptr time:CMClockGetTime(CMClockGetHostTimeClock())];
    });
    dispatch_resume(_idle);
}

- (void)stop:(BOOL)sink {
    if (sink) return void(_generation++);
    if (_readers == 0 || --_readers > 0) return;
    dispatch_source_cancel(_idle);
    _idle = nil;
}

// The rest answers questions of macOS about the program and the camera.

- (BOOL)connectClient:(CMIOExtensionClient*)client error:(NSError**)error {
    return YES;
}
- (void)disconnectClient:(CMIOExtensionClient*)client {
}

- (NSSet<CMIOExtensionProperty>*)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyProviderManufacturer,
                                 CMIOExtensionPropertyDeviceModel,
                                 CMIOExtensionPropertyDeviceTransportType, nil];
}
- (CMIOExtensionProviderProperties*)providerPropertiesForProperties:
                                        (NSSet<CMIOExtensionProperty>*)properties
                                                              error:(NSError**)error {
    CMIOExtensionProviderProperties* p =
        [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer])
        p.manufacturer = @"Yaobcast";
    return p;
}
- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties*)p error:(NSError**)error {
    return YES;
}
- (CMIOExtensionDeviceProperties*)devicePropertiesForProperties:
                                      (NSSet<CMIOExtensionProperty>*)properties
                                                          error:(NSError**)error {
    CMIOExtensionDeviceProperties* p =
        [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) p.model = @"Yaobcast";
    if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType])
        p.transportType = @(kIOAudioDeviceTransportTypeVirtual);
    return p;
}
- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties*)p error:(NSError**)error {
    return YES;
}
@end

int main() {
    @autoreleasepool {
        static Camera* camera = [Camera new];
        if (!camera) return 1;
        [CMIOExtensionProvider startServiceWithProvider:camera.provider];
        CFRunLoopRun();
    }
}
