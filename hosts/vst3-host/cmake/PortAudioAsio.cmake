# Windows only. Keep the PortAudio checkout immutable and patch a private copy
# of the pinned ASIO backend. Match counts deliberately reject source drift.
# When updating the pin, review each anchor and run testPortAudioBackendAdaptation.
function(soundor_pa_replace_required var old new label)
  set(expected_count 1)
  if(ARGC GREATER 4)
    set(expected_count "${ARGV4}")
  endif()
  set(src "${${var}}")
  set(found_count 0)
  set(search "${src}")
  string(LENGTH "${old}" old_len)
  while(TRUE)
    string(FIND "${search}" "${old}" pos)
    if(pos EQUAL -1)
      break()
    endif()
    math(EXPR found_count "${found_count} + 1")
    math(EXPR next_pos "${pos} + ${old_len}")
    string(SUBSTRING "${search}" "${next_pos}" -1 search)
  endwhile()
  if(NOT found_count EQUAL expected_count)
    message(FATAL_ERROR
      "PortAudio pa_asio.cpp adaptation failed (${label}): expected ${expected_count} match(es), found ${found_count}")
  endif()
  string(REPLACE "${old}" "${new}" updated "${src}")
  set(${var} "${updated}" PARENT_SCOPE)
endfunction()

function(soundor_adapt_portaudio_asio source output)
  file(READ "${source}" soundor_pa_asio_src)
  string(REPLACE "\r\n" "\n" soundor_pa_asio_updated "${soundor_pa_asio_src}")

  # 1. ASIO SDK 2.3.5 ASIOInt32 signatures (upstream PortAudio PR #1210).
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static void bufferSwitch(long index, ASIOBool processNow);]=]
    [=[static void bufferSwitch(ASIOInt32 index, ASIOBool processNow);]=]
    "ASIOInt32 bufferSwitch decl")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static ASIOTime *bufferSwitchTimeInfo(ASIOTime *timeInfo, long index, ASIOBool processNow);]=]
    [=[static ASIOTime *bufferSwitchTimeInfo(ASIOTime *timeInfo, ASIOInt32 index, ASIOBool processNow);]=]
    "ASIOInt32 bufferSwitchTimeInfo decl")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static long asioMessages(long selector, long value, void* message, double* opt);]=]
    [=[static ASIOInt32 asioMessages(ASIOInt32 selector, ASIOInt32 value, void* message, double* opt);]=]
    "ASIOInt32 asioMessages decl")
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    long inputChannelCount, outputChannelCount;
    long bufferMinSize, bufferMaxSize, bufferPreferredSize, bufferGranularity;]=]
[=[    ASIOInt32 inputChannelCount, outputChannelCount;
    ASIOInt32 bufferMinSize, bufferMaxSize, bufferPreferredSize, bufferGranularity;]=]
    "ASIOInt32 PaAsioDriverInfo")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    long asioInputLatencyFrames, asioOutputLatencyFrames;]=]
    [=[    ASIOInt32 asioInputLatencyFrames, asioOutputLatencyFrames;]=]
    "ASIOInt32 PaAsioStream latencies")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    long numSources=32;]=]
    [=[    ASIOInt32 numSources=32;]=]
    "ASIOInt32 numSources")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static void bufferSwitch(long index, ASIOBool directProcess)]=]
    [=[static void bufferSwitch(ASIOInt32 index, ASIOBool directProcess)]=]
    "ASIOInt32 bufferSwitch def")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static ASIOTime *bufferSwitchTimeInfo( ASIOTime *timeInfo, long index, ASIOBool directProcess )]=]
    [=[static ASIOTime *bufferSwitchTimeInfo( ASIOTime *timeInfo, ASIOInt32 index, ASIOBool directProcess )]=]
    "ASIOInt32 bufferSwitchTimeInfo def")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static long asioMessages(long selector, long value, void* message, double* opt)]=]
    [=[static ASIOInt32 asioMessages(ASIOInt32 selector, ASIOInt32 value, void* message, double* opt)]=]
    "ASIOInt32 asioMessages def")

  # 2. Private lock-free state accessors for invalidation generation, uncertain
  #    disposal preservation, latency validity, expected rate bits, and actual
  #    driver buffer frames, plus immutable per-stream open generation and
  #    shared final publication gate.
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    unsigned long framesPerHostCallback;]=]
[=[    unsigned long framesPerHostCallback;
    unsigned long soundorOpenGeneration;]=]
    "PaAsioStream soundorOpenGeneration field")

  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static PaAsioStream *theAsioStream = 0; /* due to ASIO sdk limitations there can be only one stream */]=]
[=[#include "AsioPublication.h"

static PaAsioStream *theAsioStream = 0; /* due to ASIO sdk limitations there can be only one stream */
static volatile LONG soundorAsioGeneration_ = 0;
static volatile LONG soundorAsioPreserved_ = 0;
static volatile LONG soundorAsioLatencyValid_ = 0;
static volatile LONG soundorAsioDriverFrames_ = 0;
static volatile LONG64 soundorAsioExpectedRateBits_ = 0;

static LONG64 soundorDoubleToBits(double value)
{
    LONG64 bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static double soundorBitsToDouble(LONG64 bits)
{
    double value = 0.0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

extern "C" unsigned long SoundorAsioGeneration()
{
    return static_cast<unsigned long>(InterlockedCompareExchange(&soundorAsioGeneration_, 0, 0));
}

extern "C" bool SoundorAsioPreserved()
{
    return InterlockedCompareExchange(&soundorAsioPreserved_, 0, 0) != 0;
}

extern "C" bool SoundorAsioLatencyValid()
{
    return InterlockedCompareExchange(&soundorAsioLatencyValid_, 0, 0) != 0;
}

extern "C" unsigned long SoundorAsioDriverFrames()
{
    return static_cast<unsigned long>(InterlockedCompareExchange(&soundorAsioDriverFrames_, 0, 0));
}]=]
    "Soundor ASIO private state accessors")

  # 3. Never mutate the ASIO driver's sample rate: reject any current-rate
  #    mismatch before calling ASIOSetSampleRate (closes query/open race).
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    if (oldRate != sampleRate){
        /* Set sample rate */

        PA_DEBUG(("before ASIOSetSampleRate(%f)\n",sampleRate));

        /*
            If you have problems with some drivers when externally clocked,
            try switching on the following line and commenting out the one after it.
            See IsUsingExternalClockSource() for more info.
        */
        //if( IsUsingExternalClockSource() ){
        if( false ){
            asioError = ASIOSetSampleRate( 0 );
        }else{
            asioError = ASIOSetSampleRate( sampleRate );
        }
        if( asioError != ASE_OK )
        {
            result = paInvalidSampleRate;
            PA_DEBUG(("ERROR: ASIOSetSampleRate: %s\n", PaAsio_GetAsioErrorText(asioError) ));
            goto error;
        }
        PA_DEBUG(("after ASIOSetSampleRate(%f)\n",sampleRate));
    }]=]
[=[    if (oldRate != sampleRate){
        result = paInvalidSampleRate;
        PA_DEBUG(("ERROR: refusing sample rate change to %f; driver rate is %f\n", sampleRate, oldRate));
        goto error;
    }]=]
    "non-mutating ValidateAndSetSampleRate")

  # 4. Capture immutable open generation and publish expected rate bits before
  #    ASIOCreateBuffers (lifetime-independent for sampleRateChanged), check
  #    ASIOGetLatencies, and publish driver frames.
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    asioError = ASIOCreateBuffers( stream->asioBufferInfos,]=]
[=[    stream->soundorOpenGeneration = SoundorAsioGeneration();
    InterlockedExchange64(&soundorAsioExpectedRateBits_, soundorDoubleToBits(sampleRate));
    asioError = ASIOCreateBuffers( stream->asioBufferInfos,]=]
    "publish expected sample rate before ASIOCreateBuffers")

  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    ASIOGetLatencies( &stream->asioInputLatencyFrames, &stream->asioOutputLatencyFrames );]=]
[=[    stream->asioInputLatencyFrames = 0;
    stream->asioOutputLatencyFrames = 0;
    if( ASIOGetLatencies( &stream->asioInputLatencyFrames, &stream->asioOutputLatencyFrames ) == ASE_OK
        && stream->asioInputLatencyFrames >= 0 && stream->asioOutputLatencyFrames >= 0 )
    {
        InterlockedExchange(&soundorAsioLatencyValid_, 1);
    }
    else
    {
        stream->asioInputLatencyFrames = 0;
        stream->asioOutputLatencyFrames = 0;
        InterlockedExchange(&soundorAsioLatencyValid_, 0);
    }]=]
    "checked ASIOGetLatencies")

  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    stream->framesPerHostCallback = framesPerHostBuffer;]=]
[=[    stream->framesPerHostCallback = framesPerHostBuffer;
    InterlockedExchange(&soundorAsioDriverFrames_, static_cast<LONG>(framesPerHostBuffer));]=]
    "publish actual framesPerHostCallback")

  # 5. Checked ASIODisposeBuffers before freeing stream memory in OpenStream
  #    error path and CloseStream; latch SoundorAsioPreserved on disposal error.
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[error:
    PA_DEBUG(("goto errored\n"));
    if( stream )]=]
[=[error:
    PA_DEBUG(("goto errored\n"));
    if( asioBuffersCreated )
    {
        ASIOError disposeError = ASIODisposeBuffers();
        if( disposeError != ASE_OK )
        {
            InterlockedExchange(&soundorAsioPreserved_, 1);
            PA_ASIO_SET_LAST_ASIO_ERROR( disposeError );
            return result != paNoError ? result : paUnanticipatedHostError;
        }
        asioBuffersCreated = 0;
    }
    InterlockedExchange64(&soundorAsioExpectedRateBits_, 0);
    if( stream )]=]
    "OpenStream checked disposal before free")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[static PaError CloseStream( PaStream* s )
{
    PaError result = paNoError;
    PaAsioStream *stream = (PaAsioStream*)s;

    /*
        IMPLEMENT ME:
            - additional stream closing + cleanup
    */

    PaUtil_TerminateBufferProcessor( &stream->bufferProcessor );
    PaUtil_TerminateStreamRepresentation( &stream->streamRepresentation );

    stream->asioHostApi->openAsioDeviceIndex = paNoDevice;

    CloseHandle( stream->completedBuffersPlayedEvent );

    /* Using blocking i/o interface... */
    if( stream->blockingState )
    {
        PaUtil_TerminateBufferProcessor( &stream->blockingState->bufferProcessor );

        if( stream->inputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->readRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->readStreamBuffer  );
            CloseHandle( stream->blockingState->readFramesReadyEvent );
        }
        if( stream->outputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->writeRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->writeStreamBuffer );
            CloseHandle( stream->blockingState->writeBuffersReadyEvent );
        }

        PaUtil_FreeMemory( stream->blockingState );
    }

    PaUtil_FreeMemory( stream->asioBufferInfos );
    PaUtil_FreeMemory( stream->asioChannelInfos );
    PaUtil_FreeMemory( stream->bufferPtrs );
    PaUtil_FreeMemory( stream );

    ASIODisposeBuffers();
    UnloadAsioDriver();

    theAsioStream = 0;

    return result;
}]=]
[=[static PaError CloseStream( PaStream* s )
{
    PaError result = paNoError;
    PaAsioStream *stream = (PaAsioStream*)s;

    ASIOError disposeError = ASIODisposeBuffers();
    if( disposeError != ASE_OK )
    {
        InterlockedExchange(&soundorAsioPreserved_, 1);
        PA_ASIO_SET_LAST_ASIO_ERROR( disposeError );
        return paUnanticipatedHostError;
    }

    UnloadAsioDriver();
    theAsioStream = 0;
    InterlockedExchange64(&soundorAsioExpectedRateBits_, 0);
    InterlockedExchange(&soundorAsioDriverFrames_, 0);
    InterlockedExchange(&soundorAsioLatencyValid_, 0);

    PaUtil_TerminateBufferProcessor( &stream->bufferProcessor );
    PaUtil_TerminateStreamRepresentation( &stream->streamRepresentation );

    stream->asioHostApi->openAsioDeviceIndex = paNoDevice;

    CloseHandle( stream->completedBuffersPlayedEvent );

    /* Using blocking i/o interface... */
    if( stream->blockingState )
    {
        PaUtil_TerminateBufferProcessor( &stream->blockingState->bufferProcessor );

        if( stream->inputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->readRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->readStreamBuffer  );
            CloseHandle( stream->blockingState->readFramesReadyEvent );
        }
        if( stream->outputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->writeRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->writeStreamBuffer );
            CloseHandle( stream->blockingState->writeBuffersReadyEvent );
        }

        PaUtil_FreeMemory( stream->blockingState );
    }

    PaUtil_FreeMemory( stream->asioBufferInfos );
    PaUtil_FreeMemory( stream->asioChannelInfos );
    PaUtil_FreeMemory( stream->bufferPtrs );
    PaUtil_FreeMemory( stream );

    return result;
}]=]
    "CloseStream checked disposal before free")

  # 6a. Re-check lock-free generation at final output publication on the fully
  #     converted driver buffer immediately before optional ASIOOutputReady(),
  #     clearing all output channels on mismatch even when PortAudio's buffer
  #     processor emitted previously queued samples without a fresh callback.
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[                PaUtil_EndCpuLoadMeasurement( &theAsioStream->cpuLoadMeasurer, framesProcessed );

                // Finally if the driver supports the ASIOOutputReady() optimization,
                // do it here, all data are in place
                if( theAsioStream->postOutput )
                    ASIOOutputReady();]=]
[=[                PaUtil_EndCpuLoadMeasurement( &theAsioStream->cpuLoadMeasurer, framesProcessed );

                // Final lock-free publication gate on the converted driver buffer,
                // immediately before optional ASIOOutputReady and regardless of postOutput.
                soundor::vst3host::finalizeDriverOutputPublication(
                    theAsioStream->soundorOpenGeneration,
                    &SoundorAsioGeneration,
                    theAsioStream->postOutput,
                    [&]() noexcept { ZeroOutputBuffers( theAsioStream, index ); },
                    []() noexcept { ASIOOutputReady(); });]=]
    "final driver output publication gate")

  # 6b. Increment invalidation generation on genuine/invalid sampleRateChanged
  #    using lifetime-independent expected rate bits (never touching non-atomic
  #    theAsioStream), plus kAsioBufferSizeChange, kAsioResetRequest, and
  #    kAsioLatenciesChanged.
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    (void) sRate; /* unused parameter */
    PA_DEBUG( ("sampleRateChanged : %d \n", sRate));]=]
[=[    const LONG64 expectedBits = InterlockedCompareExchange64(&soundorAsioExpectedRateBits_, 0, 0);
    double expectedRate = 0.0;
    if( expectedBits != 0 )
        expectedRate = soundorBitsToDouble(expectedBits);
    if( expectedBits == 0 || !(sRate > 0.0) || !(sRate == expectedRate) )
        InterlockedIncrement(&soundorAsioGeneration_);
    PA_DEBUG( ("sampleRateChanged : %f \n", (double)sRate));]=]
    "sampleRateChanged invalidation")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        case kAsioSelectorSupported:
            if(value == kAsioResetRequest
            || value == kAsioEngineVersion
            || value == kAsioResyncRequest
            || value == kAsioLatenciesChanged]=]
[=[        case kAsioSelectorSupported:
            if(value == kAsioResetRequest
            || value == kAsioBufferSizeChange
            || value == kAsioEngineVersion
            || value == kAsioResyncRequest
            || value == kAsioLatenciesChanged]=]
    "kAsioBufferSizeChange selector support")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        case kAsioBufferSizeChange:
            //printf("kAsioBufferSizeChange \n");
            break;

        case kAsioResetRequest:
            // defer the task and perform the reset of the driver during the next "safe" situation
            // You cannot reset the driver right now, as this code is called from the driver.
            // Reset the driver is done by completely destruct is. I.e. ASIOStop(), ASIODisposeBuffers(), Destruction
            // Afterwards you initialize the driver again.

            /*FIXME: commented the next line out

                see: "PA/ASIO ignores some driver notifications it probably shouldn't"
                http://www.portaudio.com/trac/ticket/108
            */
            //asioDriverInfo.stopped;  // In this sample the processing will just stop
            ret = 1L;
            break;]=]
[=[        case kAsioBufferSizeChange:
            InterlockedIncrement(&soundorAsioGeneration_);
            ret = 1L;
            break;

        case kAsioResetRequest:
            InterlockedIncrement(&soundorAsioGeneration_);
            ret = 1L;
            break;]=]
    "kAsioBufferSizeChange and kAsioResetRequest invalidation")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        case kAsioLatenciesChanged:
            // This will inform the host application that the drivers were latencies changed.
            // Beware, it this does not mean that the buffer sizes have changed!
            // You might need to update internal delay data.
            ret = 1L;
            //printf("kAsioLatenciesChanged \n");
            break;]=]
[=[        case kAsioLatenciesChanged:
            InterlockedIncrement(&soundorAsioGeneration_);
            ret = 1L;
            break;]=]
    "kAsioLatenciesChanged invalidation")

  # 7. Verify live driver rate immediately before ASIOStart and leave failed
  #    ASIOStart abortable (do not mark isStopped = 1 so pa_front.c runs abort).
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        /* initialize these variables before the callback has a chance to be invoked */
        stream->isStopped = 0;
        stream->isActive = 1;
        stream->streamFinishedCallbackCalled = false;

        asioError = ASIOStart();
        if( asioError != ASE_OK )
        {
            stream->isStopped = 1;
            stream->isActive = 0;

            result = paUnanticipatedHostError;
            PA_ASIO_SET_LAST_ASIO_ERROR( asioError );
        }]=]
[=[        ASIOSampleRate liveRate = 0.0;
        ASIOError rateError = ASIOGetSampleRate( &liveRate );
        if( rateError != ASE_OK || !(liveRate > 0.0) || liveRate != stream->streamRepresentation.streamInfo.sampleRate )
        {
            result = paInvalidSampleRate;
            PA_ASIO_SET_LAST_ASIO_ERROR( rateError );
            return result;
        }

        /* initialize these variables before the callback has a chance to be invoked */
        stream->isStopped = 0;
        stream->isActive = 1;
        stream->streamFinishedCallbackCalled = false;

        asioError = ASIOStart();
        if( asioError != ASE_OK )
        {
            /* Leave stream->isStopped = 0 so Pa_AbortStream() is not bypassed
               if the driver began callbacks despite returning an error. */
            stream->isActive = 0;

            result = paUnanticipatedHostError;
            PA_ASIO_SET_LAST_ASIO_ERROR( asioError );
        }]=]
    "StartStream pre-start rate check and abortable failed start")

  # 8. Propagate paTimedOut when EnsureCallbackHasCompleted times out with an
  #    in-flight callback on both StopStream and AbortStream (exact count = 2).
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[static void EnsureCallbackHasCompleted( PaAsioStream *stream )
{
    // make sure that the callback is not still in-flight after ASIOStop()
    // returns. This has been observed to happen on the Hoontech DSP24 for
    // example.
    int count = 2000;  // only wait for 2 seconds, rather than hanging.
    while( stream->reenterCount != -1 && count > 0 )
    {
        Sleep(1);
        --count;
    }
}]=]
[=[static PaError EnsureCallbackHasCompleted( PaAsioStream *stream )
{
    // make sure that the callback is not still in-flight after ASIOStop()
    // returns. This has been observed to happen on the Hoontech DSP24 for
    // example.
    int count = 2000;  // only wait for 2 seconds, rather than hanging.
    while( stream->reenterCount != -1 && count > 0 )
    {
        Sleep(1);
        --count;
    }
    return stream->reenterCount == -1 ? paNoError : paTimedOut;
}]=]
    "EnsureCallbackHasCompleted return status")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    asioError = ASIOStop();
    if( asioError == ASE_OK )
    {
        EnsureCallbackHasCompleted( stream );
    }]=]
[=[    asioError = ASIOStop();
    if( asioError == ASE_OK )
    {
        PaError callbackResult = EnsureCallbackHasCompleted( stream );
        if( callbackResult != paNoError )
            result = callbackResult;
    }]=]
    "StopStream and AbortStream callback completion timeout propagation" 2)

  # Fail-closed verification on the generated source.
  string(FIND "${soundor_pa_asio_updated}" "ASIOSetSampleRate(" soundor_pa_set_sr_pos)
  if(NOT soundor_pa_set_sr_pos EQUAL -1)
    message(FATAL_ERROR "PortAudio pa_asio.cpp adaptation failed: ASIOSetSampleRate() call remained")
  endif()
  string(FIND "${soundor_pa_asio_updated}" "        EnsureCallbackHasCompleted( stream );" soundor_pa_unchecked_wait)
  if(NOT soundor_pa_unchecked_wait EQUAL -1)
    message(FATAL_ERROR "PortAudio pa_asio.cpp adaptation failed: unchecked EnsureCallbackHasCompleted() call remained")
  endif()

  cmake_path(GET output PARENT_PATH directory)
  file(MAKE_DIRECTORY "${directory}")
  set(soundor_write_pa_asio TRUE)
  if(EXISTS "${output}")
    file(READ "${output}" soundor_existing_pa_asio)
    if("${soundor_existing_pa_asio}" STREQUAL "${soundor_pa_asio_updated}")
      set(soundor_write_pa_asio FALSE)
    endif()
  endif()
  if(soundor_write_pa_asio)
    file(WRITE "${output}" "${soundor_pa_asio_updated}")
  endif()
endfunction()
