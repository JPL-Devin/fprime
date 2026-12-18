// ======================================================================
// \title  ComQueue.hpp
// \author vbai
// \brief  hpp file for ComQueue component implementation class
// ======================================================================

#ifndef Svc_ComQueue_HPP
#define Svc_ComQueue_HPP

#include <Fw/Buffer/Buffer.hpp>
#include <Fw/Com/ComBuffer.hpp>
#include <Svc/ComQueue/ComQueueComponentAc.hpp>
#include <Utils/Types/Queue.hpp>
#include <atomic>
#include <limits>
#include "Fw/Types/MemAllocator.hpp"
#include "Os/Mutex.hpp"

namespace Svc {

// ----------------------------------------------------------------------
// Types
// ----------------------------------------------------------------------

class ComQueue final : public ComQueueComponentBase {
    // Added to enable easy testing of set queue priority command
    friend class ComQueueTester;

    //! State of the currently transmitted buffer
    enum BufferState { OWNED, UNOWNED };

  public:
    //!< Count of com queues, each fed by comPacketQueueIn[N] and comPacketQueueWithContextIn[N]
    static const FwIndexType COM_PORT_COUNT = ComQueueComponentBase::NUM_COMPACKETQUEUEIN_INPUT_PORTS;

    //!< Count of buffer queues, each fed by bufferQueueIn[N] and bufferQueueWithContextIn[N]
    static const FwIndexType BUFFER_PORT_COUNT = ComQueueComponentBase::NUM_BUFFERQUEUEIN_INPUT_PORTS;

    static_assert(ComQueueComponentBase::NUM_COMPACKETQUEUEWITHCONTEXTIN_INPUT_PORTS == COM_PORT_COUNT,
                  "Legacy and context-aware com port arrays must be the same size");
    static_assert(ComQueueComponentBase::NUM_BUFFERQUEUEWITHCONTEXTIN_INPUT_PORTS == BUFFER_PORT_COUNT,
                  "Legacy and context-aware buffer port arrays must be the same size");
    static_assert((COM_PORT_COUNT + BUFFER_PORT_COUNT) <= std::numeric_limits<FwIndexType>::max(),
                  "FwIndexType not large enough to hold com and buffer ports");
    //!< Total count of queues
    static const FwIndexType TOTAL_PORT_COUNT = COM_PORT_COUNT + BUFFER_PORT_COUNT;

    /**
     * \brief configuration data for each queue
     *
     * Each queue must be configured to specify the depth of the queue and the priority of the queue. Depth must be a
     * non-negative integer indicating the number of messages before overflow. A depth of 0 disables the given queue and
     * any message sent to it will overflow.
     *
     * Priority is an integer between 0 (inclusive) and TOTAL_PORT_COUNT (exclusive). Queues with lower priority values
     * will be serviced first. Priorities may be repeated and queues sharing priorities will be serviced in a balanced
     * manner.
     *
     * Queue mode determines whether messages are dequeued in FIFO or LIFO order.
     *
     * Overflow mode determines whether the newest or oldest message is dropped when the queue is full.
     */
    struct QueueConfigurationEntry {
        FwSizeType depth;                       //!< Depth of the queue [0, infinity)
        FwIndexType priority;                   //!< Priority of the queue [0, TOTAL_PORT_COUNT)
        Types::QueueMode mode;                  //!< Queue mode (FIFO or LIFO)
        Types::QueueOverflowMode overflowMode;  //!< Overflow handling mode (DROP_NEWEST or DROP_OLDEST)
    };

    /**
     * \brief configuration table for each queue
     *
     * This table should be filled-out and passed to the configure method of this component. It represents the
     * port-by-port configuration information for the associated queue. Each entry specifies the queue's depth and
     * priority.
     *
     * Entries are specified in-order first addressing Fw::Com ports then Fw::Buffer ports.
     */
    struct QueueConfigurationTable {
        QueueConfigurationEntry entries[TOTAL_PORT_COUNT];
        /**
         * \brief constructs a basic un-prioritized table with depth 0
         */
        QueueConfigurationTable();
    };

  private:
    // ----------------------------------------------------------------------
    // Internal data structures
    // ----------------------------------------------------------------------

    /**
     * Serializes a (data, FrameContext) pair into a fixed-size queue slot. Data may be an
     * Fw::ComBuffer or an Fw::Buffer. Deserialization is not supported; see PairDeserializer.
     */
    template <typename DataType>
    class PairSerializer final : public Fw::Serializable {
      public:
        PairSerializer(const DataType& data, const ComCfg::FrameContext& context)
            : Fw::Serializable(), m_data(data), m_context(context) {}
        Fw::SerializeStatus serializeTo(Fw::SerialBufferBase& buffer,
                                        Fw::Endianness mode = Fw::Endianness::BIG) const override {
            Fw::SerializeStatus status = buffer.serializeFrom(this->m_data, mode);
            if (status == Fw::FW_SERIALIZE_OK) {
                status = buffer.serializeFrom(this->m_context, mode);
            }
            return status;
        }
        Fw::SerializeStatus deserializeFrom(Fw::SerialBufferBase& buffer,
                                            Fw::Endianness mode = Fw::Endianness::BIG) override {
            FW_ASSERT(false);  // PairSerializer is write-only
            return Fw::FW_DESERIALIZE_TYPE_MISMATCH;
        }

      private:
        const DataType& m_data;
        const ComCfg::FrameContext& m_context;
    };

    /**
     * Deserializes a (data, FrameContext) pair out of a fixed-size queue slot. Data may be an
     * Fw::ComBuffer or an Fw::Buffer. Serialization is not supported; see PairSerializer.
     */
    template <typename DataType>
    class PairDeserializer final : public Fw::Serializable {
      public:
        PairDeserializer(DataType& data, ComCfg::FrameContext& context)
            : Fw::Serializable(), m_data(data), m_context(context) {}
        Fw::SerializeStatus serializeTo(Fw::SerialBufferBase& buffer,
                                        Fw::Endianness mode = Fw::Endianness::BIG) const override {
            FW_ASSERT(false);  // PairDeserializer is read-only
            return Fw::FW_SERIALIZE_FORMAT_ERROR;
        }
        Fw::SerializeStatus deserializeFrom(Fw::SerialBufferBase& buffer,
                                            Fw::Endianness mode = Fw::Endianness::BIG) override {
            Fw::SerializeStatus status = buffer.deserializeTo(this->m_data, mode);
            if (status == Fw::FW_SERIALIZE_OK) {
                status = buffer.deserializeTo(this->m_context, mode);
            }
            return status;
        }

      private:
        DataType& m_data;
        ComCfg::FrameContext& m_context;
    };

    /**
     * Storage for internal queue metadata. This is stored in the prioritized list and contains indices to the the
     * un-prioritized queue objects. Depth and priority is copied from the configuration supplied by the configure
     * method. Index and message size are calculated by the configuration call.
     */
    struct QueueMetadata {
        FwSizeType depth;                       //!< Depth of the queue in messages
        FwIndexType priority;                   //!< Priority of the queue
        Types::QueueMode mode;                  //!< Queue mode (FIFO or LIFO)
        Types::QueueOverflowMode overflowMode;  //!< Overflow handling mode
        FwIndexType index;                      //!< Index of this queue in m_queues
        FwSizeType msgSize;                     //!< Message size of messages in this queue
    };

    /**
     * State of the component.
     */
    enum SendState {
        READY,   //!< Component is ready to send next priority message
        WAITING  //!< Component is waiting for status of the last sent message
    };

  public:
    // ----------------------------------------------------------------------
    // Construction, initialization, and destruction
    // ----------------------------------------------------------------------

    //! Construct object ComQueue
    //!
    ComQueue(const char* const compName /*!< The component name */
    );

    //! Destroy object ComQueue
    //!
    ~ComQueue();

    //! Configure the queue depths, priorities, and memory allocation for the component
    //!
    //! Takes in the queue depth and priority per-port in order from Fw::Com through Fw::Buffer ports. Calculates the
    //! queue metadata stored `m_prioritizedList` and then sorts that list by priority.
    void configure(
        const QueueConfigurationTable& queueConfig,  //!< Table of the configuration properties for the component
        FwEnumStoreType allocationId,                //!< Identifier used  when dealing with the Fw::MemAllocator
        Fw::MemAllocator& allocator                  //!< Fw::MemAllocator used to acquire memory
    );

    //! Deallocate resources and cleanup ComQueue
    //!
    void cleanup();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    //! Handler implementation for command FLUSH_QUEUE
    //!
    //! Flush a specific queue. This will discard all queued data in the specified queue removing it from eventual
    //! downlink. Buffers requiring ownership return will be returned via the bufferReturnOut port.
    void FLUSH_QUEUE_cmdHandler(FwOpcodeType opCode,              //!< The opcode
                                U32 cmdSeq,                       //!< The command sequence number
                                const Svc::QueueType& queueType,  //!< The Queue data type
                                FwIndexType indexType  //!< The index of the queue (within the supplied type) to flush
                                ) override;

    //! Handler implementation for command FLUSH_ALL_QUEUES
    //!
    //! Flush all queues. This will discard all queued data removing it from eventual downlink. Buffers requiring
    //! ownership return will be returned via the bufferReturnOut port.
    void FLUSH_ALL_QUEUES_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                     U32 cmdSeq            //!< The command sequence number
                                     ) override;

    //! Handler for SET_QUEUE_PRIORITY command
    //!
    void SET_QUEUE_PRIORITY_cmdHandler(
        FwOpcodeType opCode,              //!< The opcode
        U32 cmdSeq,                       //!< The command sequence number
        const Svc::QueueType& queueType,  //!< The Queue data type
        FwIndexType indexType,            //!< The index of the queue (within the supplied type) to modify
        FwIndexType newPriority           //!< New priority value for the queue
        ) override;

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for user-defined typed input ports
    // ----------------------------------------------------------------------

    //! Receive and queue a Fw::Buffer, reading the APID from the packet descriptor at the front of the data
    //! Deprecated: use bufferQueueWithContextIn
    //!
    void bufferQueueIn_handler(const FwIndexType portNum, /*!< The port number*/
                               Fw::Buffer& fwBuffer /*!< Buffer containing packet data*/) override;

    //! Receive and queue a Fw::Buffer along with its frame context
    //!
    void bufferQueueWithContextIn_handler(FwIndexType portNum,                 //!< The port number
                                          Fw::Buffer& data,                    //!< Buffer containing packet data
                                          const ComCfg::FrameContext& context  //!< Frame context set by the sender
                                          ) override;

    //! Receive and queue a Fw::ComBuffer, reading the APID from the packet descriptor at the front of the data
    //! Deprecated: use comPacketQueueWithContextIn
    //!
    void comPacketQueueIn_handler(const FwIndexType portNum, /*!< The port number*/
                                  Fw::ComBuffer& data,       /*!< Buffer containing packet data*/
                                  U32 context                /*!< Call context value; meaning chosen by user*/
                                  ) override;

    //! Receive and queue a Fw::ComBuffer along with its frame context
    //!
    void comPacketQueueWithContextIn_handler(FwIndexType portNum,                 //!< The port number
                                             Fw::ComBuffer& data,                 //!< Buffer containing packet data
                                             const ComCfg::FrameContext& context  //!< Frame context set by the sender
                                             ) override;

    //! Handle the status of the last sent message
    //!
    void comStatusIn_handler(const FwIndexType portNum, /*!< The port number*/
                             Fw::Success& condition     /*!<Status of communication state*/
                             ) override;

    //! Schedules the transmission of telemetry
    //!
    void run_handler(const FwIndexType portNum, /*!< The port number*/
                     U32 context                /*!<The call order*/
                     ) override;

    //! Internal interface handler for runInternal
    void runInternal_internalInterfaceHandler() override;

    //! Overflow hook for runInternal
    void runInternal_overflowHook() override;

    //! Handler implementation for dataReturnIn
    //!
    //! Port for returning ownership of Fw::Buffer to its sender
    void dataReturnIn_handler(FwIndexType portNum,  //!< The port number
                              Fw::Buffer& data,
                              const ComCfg::FrameContext& context) override;

    // ----------------------------------------------------------------------
    // Hook implementations for typed async input ports
    // ----------------------------------------------------------------------

    //! Records an Fw::ComBuffer rejected by the async input queue
    void comPacketQueueIn_overflowHook(FwIndexType portNum, Fw::ComBuffer& data, U32 context) override;

    //! Returns an Fw::Buffer rejected by the async input queue to its sender
    void bufferQueueIn_overflowHook(FwIndexType portNum,  //!< The port number
                                    Fw::Buffer& fwBuffer  //!< The buffer
                                    ) override;

    //! Records an Fw::ComBuffer with context rejected by the async input queue
    void comPacketQueueWithContextIn_overflowHook(FwIndexType portNum,                 //!< The port number
                                                  Fw::ComBuffer& data,                 //!< The com buffer
                                                  const ComCfg::FrameContext& context  //!< The frame context
                                                  ) override;

    //! Returns an Fw::Buffer with context rejected by the async input queue to its sender
    void bufferQueueWithContextIn_overflowHook(FwIndexType portNum,                 //!< The port number
                                               Fw::Buffer& data,                    //!< The buffer
                                               const ComCfg::FrameContext& context  //!< The frame context
                                               ) override;

    // ----------------------------------------------------------------------
    // Helper Functions
    // ----------------------------------------------------------------------

    //! Enqueues an Fw::ComBuffer and its frame context on the appropriate com queue
    //!
    bool enqueue(const FwIndexType queueNum,          //!< Index of the queue to enqueue the message
                 const Fw::ComBuffer& data,           //!< Com buffer to enqueue
                 const ComCfg::FrameContext& context  //!< Frame context to enqueue with the data
    );

    //! Enqueues an Fw::Buffer and its frame context on the appropriate buffer queue
    //!
    bool enqueue(const FwIndexType queueNum,          //!< Index of the queue to enqueue the message
                 const Fw::Buffer& data,              //!< Buffer to enqueue
                 const ComCfg::FrameContext& context  //!< Frame context to enqueue with the data
    );

    //! Builds a frame context whose APID is peeked from the packet descriptor at the front of the data
    //!
    //! Asserts when the data is shorter than a packet descriptor or the descriptor is not a ComCfg::Apid value
    //!
    static ComCfg::FrameContext contextFromDescriptor(U8* data,        //!< Pointer to the packet data, only read
                                                      FwSizeType size  //!< Size of the packet data
    );

    //! Enqueues an Fw::ComBuffer received on either com port array
    //!
    void enqueueFromComPort(FwIndexType portNum,                 //!< Com port the message arrived on
                            const Fw::ComBuffer& data,           //!< Packet data
                            const ComCfg::FrameContext& context  //!< Frame context to store with the data
    );

    //! Enqueues an Fw::Buffer received on either buffer port array, returning it to its sender when rejected
    //!
    void enqueueFromBufferPort(FwIndexType portNum,                 //!< Buffer port the message arrived on
                               Fw::Buffer& buffer,                  //!< Buffer containing packet data
                               const ComCfg::FrameContext& context  //!< Frame context to store with the data
    );

    //! Counts an Fw::ComBuffer rejected by the async input queue
    //!
    void countComIngressDrop(FwIndexType portNum  //!< Com port the message arrived on
    );

    //! Counts an Fw::Buffer rejected by the async input queue and returns it to its sender
    //!
    void returnDroppedIngressBuffer(FwIndexType portNum,  //!< Buffer port the message arrived on
                                    Fw::Buffer& buffer    //!< Buffer to return
    );

    //! Handles overflow events, throttling, and queue processing after an enqueue attempt
    //! \return true when the message was accepted onto the queue, false otherwise
    //!
    bool handleEnqueueStatus(const FwIndexType queueNum,       //!< Index of the queue enqueued to
                             QueueType queueType,              //!< Type of the queue and message data
                             const FwIndexType portNum,        //!< Port number associated with the queue
                             const bool preEmptiveOverflow,    //!< Whether an entry was pre-emptively dropped
                             const Fw::SerializeStatus status  //!< Status of the enqueue attempt
    );

    //! Send a chosen Fw::ComBuffer
    //!
    void sendComBuffer(Fw::ComBuffer& comBuffer,      //!< Reference to buffer to send
                       FwIndexType queueIndex,        //!< Index of the queue emitting the message
                       ComCfg::FrameContext& context  //!< Frame context to emit; its comQueueIndex is overwritten
    );

    //! Send a chosen Fw::Buffer
    //!
    void sendBuffer(Fw::Buffer& buffer,            //!< Reference to buffer to send
                    FwIndexType queueIndex,        //!< Index of the queue emitting the message
                    ComCfg::FrameContext& context  //!< Frame context to emit; its comQueueIndex is overwritten
    );

    void drainQueue(FwIndexType queueNum  //!< Index of the queue to drain
    );

    //! Process the queues to select the next priority message
    //!
    void processQueue();

    //! Convert Queue Type & Index into single queueIndex; returns -1 when portNum is out of range for queueType
    FwIndexType getQueueNum(Svc::QueueType queueType, FwIndexType portNum);

    //! Look up the configured depth of a queue; a depth of 0 means the queue is disabled
    FwSizeType getQueueDepth(const FwIndexType queueNum  //!< Index of the queue in m_queues
    ) const;

  private:
    // ----------------------------------------------------------------------
    // Member variables
    // ----------------------------------------------------------------------
    Fw::ComBuffer m_dequeued_com_buffer;                     //!< Store a dequeued com buffer so it does not leave scope
    Types::Queue m_queues[TOTAL_PORT_COUNT];                 //!< Stores queued data waiting for transmission
    QueueMetadata m_prioritizedList[TOTAL_PORT_COUNT];       //!< Priority sorted list of queue metadata
    std::atomic<U32> m_comIngressDrops[COM_PORT_COUNT];      //!< Async ingress drops per Com port
    std::atomic<U32> m_buffIngressDrops[BUFFER_PORT_COUNT];  //!< Async ingress drops per buffer port
    U32 m_managedDrops[TOTAL_PORT_COUNT];     //!< Managed queue overflow drops, single writer (dispatch thread)
    bool m_throttle[TOTAL_PORT_COUNT];        //!< Per-queue EVR throttles
    SendState m_state;                        //!< State of the component
    std::atomic<BufferState> m_buffer_state;  //!< Ownership state of buffer, shared with the sync dataReturnIn caller
    std::atomic<bool> m_runQueued;            //!< True while a runInternal message is on the queue

    // Storage for Fw::MemAllocator properties
    FwEnumStoreType m_allocationId;  //!< Component's allocation ID
    Fw::MemAllocator* m_allocator;   //!< Pointer to Fw::MemAllocator instance for deallocation
    void* m_allocation;              //!< Pointer to allocated memory
};

}  // end namespace Svc

#endif
