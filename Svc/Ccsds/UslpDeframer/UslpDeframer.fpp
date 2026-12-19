module Svc {
module Ccsds {
    @ Deframer for the Unified Space Data Link Protocol (USLP)
    @ Per CCSDS 732.1-B-3 - Unified Space Data Link Protocol
    @ Deframes non-truncated USLP Transfer Frames carrying a variable-length
    @ TFDZ with no segmentation (construction rule 0b111) and a mandatory FECF
    passive component UslpDeframer {

        import Deframer

        @ Port to notify of a deframing error
        output port errorNotify: Ccsds.ErrorNotify

        @ Invalid or unsupported frame received that will be dropped
        event InvalidPacket() \
            severity warning low \
            format "Invalid or unsupported frame received refusing to deframe"

        @ Deframing received an invalid SCID
        event InvalidSpacecraftId(transmitted: U16, configured: U16) \
            severity warning low \
            format "Invalid Spacecraft ID Received. Received: {} | Deframer configured with: {}"

        @ Deframing received an invalid frame length
        event InvalidFrameLength(transmitted: U16, actual: FwSizeType) \
            severity warning high \
            format "Invalid frame length. Header length field specified: {} | Received data length: {}"

        @ Deframing received an invalid VCID
        event InvalidVcId(transmitted: U8, configured: U8) \
            severity activity low \
            format "Invalid Virtual Channel ID Received. Received: {} | Deframer configured with: {}"

        @ Deframing received an invalid checksum
        event InvalidCrc(transmitted: U16, computed: U16) \
            severity warning high \
            format "Invalid checksum received. Trailer specified: {} | Computed on board: {}"

        ###############################################################################
        # Standard AC Ports: Required for Channels, Events, Commands, and Parameters  #
        ###############################################################################
        @ Port for requesting the current time
        time get port timeCaller

        @ Port for sending textual representation of events
        text event port logTextOut

        @ Port for sending events to downlink
        event port logOut

        @ Port for sending telemetry channels to downlink
        telemetry port tlmOut

        @ Port to return the value of a parameter
        param get port prmGetOut

        @Port to set the value of a parameter
        param set port prmSetOut

    }
}
}
